# 阶段 31 六 owner 只读回读与缺口分析

基线：`main @ 810bfe3e601dba4ea4fabff4dc0b15f62818b74e`。工作分支
`s0/stage31-owner-readonly`。本文件只做只读回读点与缺口分析，并交付一个不接生产调用点的
纯 C 观测核心；不写 CM3/HFI/DDR/SMMU 寄存器，不打开 `platform_prepared`，不置任何 ready bit
或 eligibility，不改 `release_ready()`、boot-arg 默认值、pin、DTS、`board.toml`、
`unixnu.lock`，不做任何刷机。

## 1. 现状与本轮边界

| 项 | 取值 | 依据 |
| --- | --- | --- |
| ADT 五节点 / 五类属性 | 全部命中 | 真机会话 `73EB5288`（2026-12-20）`node_missing=0x0 attr_missing=0x0`，见 [gpu-stage31-honest-path.md](gpu-stage31-honest-path.md) §7.1 |
| `ready_mask` | `0x0` | 同一会话 `ready_mask=0 ready_required=0x3f` |
| `ready_required` | `0x3f`（六位） | [yudi_gmu31_ready.h](../scripts/yudi-gpu/yudi_gmu31_ready.h#L26-L34) |
| `prepared` / stage31 | `0` / `rc=-3` | 同一会话；`stage31_request()`/`stage32_inputs()` 仍返回 -1 |
| 本轮真机操作 | **无** | 未刷机、未读日志、未碰设备 |
| 本轮代码面 | 新增只读观测核心 + 宿主测试 + 本文件 | 未改 ready 注册表、stage5、平台 glue、boot-arg、DTS、pin |

阶段 31 的失败点已经从“ADT 解析”整体前移到“六个 owner 一位都没有上报”。本文件把这个剩余缺口
拆到每一位上，并回答“下一层真正能闭合的是哪一位”。

## 2. 六 owner 总表

`bit` 是 `YUDI_GMU31_READY_*` 的取值；“只读闭合”指**只靠读**（不写任何寄存器、不发任何请求）
就能判定该 owner 的 ready 谓词。

| owner | ready bit 语义 | 现有真实可观测事实 | 缺口 | 只读回读点（文件·函数·寄存器/ADT） | 能否只读闭合 |
| --- | --- | --- | --- | --- | --- |
| CLOCK | `1<<2`：GPUCC 根发生器/HUB 分支按平台声明的目标频点工作，且分支不是 `CLK_OFF` | ADT 七名时钟全部命中；历史真机：GPLL0 `600,001,336 Hz` 且 locked/voted、`0x62000` bit15/16=0、HUB 150 MHz 行编程后 ahb 抽头 `150,000,460 Hz`、GMU 200 MHz 行后 `cx_gmu` 抽头移动、stage13 只读审计读到 XO/HUB RCG 双 divider 与全部 CX/HUB CBCR | 无 clk framework/provider；已有只读 owner 模块但恒不上报（见 §3.1 末）；抽头测频要写 debug 仪表；CX 关闭时 GPUCC 是否可读**未验证** | GMU 窗口（ADT 已解析）`+0x31318/+0x3131c`（gmu RCG）、`+0x313ec/+0x313f0`（hub RCG）、`+0x31010/+0x31014`（xo RCG）、`+0x3111c`（ahb CBCR）、`+0x31150`（memnoc_gfx）、`+0x31430`（hub_ahb_div，只读）、`+0x31108`（GDSCR）；`yudi_gpu_rcg.c`、`yudi_gpu_hub_ahb.h`、`yudi_gpu_measure.h` | **部分**：名义值解码可只读判定；测频抽头需写仪表；读可行性前提未验证 |
| POWER | `1<<3`：`vddcx`/`vdd` rail 实际使能且电压达到目标，并有回读 | ADT `unixnu,power-domain-names` 两名命中；cmd-db `cx.lvl`=0x30000（vlvl 0x180 @ hlvl 6）；GPUCC GDSCR `0x9108` bit31 `PWR_ON` 只在探针自己写过 GDSCR 之后读到 1 | 无 regulator framework；无 SPMI/PMIC 传输；RPMh 只有写请求路径、没有“读当前 rail 电压”的语义；GDSCR 是 GDSC 状态而非 regulator 电压 | `0x9108`（GDSCR，bit31 `PWR_ON`/bit0 `SW_COLLAPSE`）、`0x953c`（HW_CTRL）经 GMU 窗口 `+0x31108/+0x3153c`；cmd-db `cx.lvl` 只读字节（`yudi_cmd_db.c`） | **否** |
| RPMH | `1<<1`：至少一次真实 RSC 请求/响应，并证明 TCS 归属 | host 合同（超时/部分/重入/错误 TCS）；**已有**生产绑定模块 `yudi_rpmh_xnu.cpp`（读 ADT apps RSC 几何、映射 DRV 窗口）；只读 TCS census（`yudi_stage40_census_adapter.c`，read32-only，写返回 `BLOCKED`）；真机 route30 只读 DRV/TCS/command 路径跑通 | 绑定模块无任何调用方；请求本身是写；TCS 归属要 AMC/trigger 写；离线 PASS 不是真机 | `0xd00 + 672*tcs` 起（`yudi_rsc_tcs_reg()`）：control `0x14`、status `0x18`、CMD_STATUS `0x3c`；ADT `qcom,rpmh-rsc` / `qcom,cmd-db` | **否** |
| ICC | `1<<0`：vote 提交完成且 `owner_epoch` 匹配（漂移必须 fail-closed） | 88 B 拓扑快照/会话摘要/poison 合同（`yudi_icc_release_provider.c`）、lease/epoch（`yudi_icc_lease.c`）；真机只读：cmd-db 目录（CO0 slave5 index26 `0x50050` 等）、会话 `22743C62` 的 16 条 CMD 全部映射 | 无生产 commit 调用点；完成需要写；`owner_epoch` 只能由一次真实提交建立 | TCS CMD_STATUS `0x3c` bit16 `COMPLETE`（只能在提交后读）、cmd-db 条目、apps RSC DRV 窗口；`yudi_icc_cmd_plan.c` 的命令表 | **否** |
| SMMU | `1<<4`：按真机 FDT 装配 context/stream，且无 fault | `yudi_smmu_audit.c` 只读审计（ID0/1/2、全 SMR/S2CR、全 CB 的 CBAR/CBA2R/SCTLR/TCR/TCR2/TTBR/MAIR/FSR/FAR）；真机 ID0=`4c017e18`、ID1=`40000016`、ID2=`00005511`、24 SMR、NUMCB=22（FDT override 21）；目标 SID `(0,0x400)/(1,0x400)/(2,0x400)/(5,0x400)` | 装配=写 SMR/S2CR/CBAR；“无 fault”只有装配后才有意义；需要 HLOS1 SMMU 时钟与 BO 内存；无生产 provider | SMMU `0x03da0000`：ID0/1/2 `0x20/0x24/0x28`、SMR `0x800+4n`、S2CR `0xc00+4n`、SGFSR `0x48`、CB FSR `0x58`、FAR `0x60/0x64`；GPUCC `0x7000` HLOS1 CBCR（GMU 窗口 `+0x2f000`）。**SMMU 本体不在 GMU 窗口内**，需要自己的 ADT 节点 | **否** |
| GMU_PREPARE | `1<<5`：固件哈希、GMU 窗口编程、HFI 队列与 ACK 布局都有真机证据 | 五节点五属性全通过；stage17 只读 GMU/HFI 26 项 preflight；stage23 stock gen7 非 BCL 序列带 32-bit readback 且保留；`yudi_gmu31_hfi_prep.c` 校验 840 B 表 + 3×4 KiB 空环；`gmu_gen70000.bin` SHA-256 `b2d3f0e2…` | 固件加载与 CM3 配置是写；HFI INIT 属 stage32；ACK 需要 CM3 运行；两入口仍返回 -1 | GMU 窗口 CM3_SYSRESET `0x1f800`、BOOT_CONFIG `0x1f801`、FW_INIT_RESULT `0x1f81c`、CM3_CFG `0x1f82d`、HFI_CTRL_STATUS/QTBL_INFO/QTBL_ADDR；GPU GBIF_HALT/ACK `0x3c45/0x3c46`（`yudi_gmu_audit.c`） | **否**（它就是 prepare 本身） |

## 3. 逐 owner 说明

### 3.1 CLOCK

**bit 语义。** 见 `yudi_gmu31_ready.h`、`docs/gpu-stage31-honest-path.md` §5：只有 RCG 读到目标
频点、HUB 频率回读一致后才允许上报。代码侧可用的解码规则已经存在：`yudi_gpu_rcg.h` 的
`SRC_SEL`（bit10:8，GPLL0_DIV=6）、`SRC_DIV`（bit4:0，`F()` 存 `2h-1`）、`HW_CLK_CTRL`（bit20）、
`ROOT_OFF`（CMD bit31）、`UPDATE`（CMD bit0）；`yudi_gpu_hub_ahb.h` 的 `0x9430` 只读 divider、
`0x911c` 的 `CLK_OFF`（bit31）。

**现有事实的等级。**
- 真机（历史会话，`porting.toml` GPU 区已记录，本轮未复验）：GPLL0 out_main `600,001,336 Hz`；
  HUB 150 MHz 行 `0x93ec/0x93f0=00100603` 编程后 ahb 抽头 `150,000,460 Hz`；GMU 200 MHz 行
  `0x9318/0x931c=2/00100602` 后 `cx_gmu` 抽头移动；stage13 只读审计（无写）读到双 divider、
  全部 CX/HUB CBCR、GDSCR/HW_CTRL、HLOS1 与 GCC GPLL0 投票位。
- 几何（本轮只读核对，纯算术）：GPUCC 常量 `0x03d90000+0xa000` **完全落在** ADT 已解析成功的
  GMU 窗口 `0x03d68000+0x37000` 内，偏移 `0x28000`，末址 `0x3d9a000 < 0x3d9f000`。
  因此 CLOCK 的回读点不需要新 ADT 节点，也不需要再引用 `YudiGpuClockProbe.cpp` 里的板常量。
- host/离线：`yudi_gpu_rcg.c`、`yudi_gpu_measure.c`、`yudi_gpu_hub_ahb.c` 的 set/restore/decode
  语义；这些是逻辑证明，不是硬件证据。

**缺口。** 没有 clk framework，也没有板级 clk provider；没有 owner 模块把“解码结果 = 平台声明
目标”变成一位；抽头测频必须写 debug mux/postdiv/CBCR 与 GCC 测量计数器（仪表写，不是时钟树写，
但仍然是写）；`unixnu,clock-names` 只证明 DTS 声明了七个时钟名，**不能**证明任何一个时钟在开。

**为什么还不能闭合。** (a) 生产里没有 provider/owner 模块；(b) 抽头测频越界到写；
(c) “CX 关闭时 GPUCC 是否可读”没有任何真机证据——若必须先 vote CX（写）才能读，则 CLOCK 也
不满足纯只读。

**2026-12-20 更新（本节"没有 owner 模块"的说法已过时）。** CLOCK 的只读 ready 生产者已经存在：
`3775ca1`（main 合并提交 `dabee78`），见 [gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md)。
它会读 GCC/GPUCC 并逐条判定六个条件，但条件 6（实测频点）结构性 `UNKNOWN(write-required)`，
所以它**读得到却恒不上报**，`ready_mask` bit2 仍为 0——"一位都没有"这个结论不变，变的只是
原因从"没有生产者"变成"生产者存在但无法上报"。

### 3.2 POWER

`unixnu,power-domain-names` 命中只说明 FDT 声明了 `vddcx`/`vdd`。cmd-db 的 `cx.lvl=0x30000`
（vlvl `0x180` @ hlvl 6）是**允许的档位表**，不是当前投票值。GPUCC 的 GDSCR `0x9108` 能读
`PWR_ON`（bit31）与 `SW_COLLAPSE`（bit0），但那是 GDSC 域状态，而且历史读数是在探针自己写
GDSCR 之后取得的——“自己刚写的”当外部事实会直接制造伪造。regulator 电压只能经 SPMI/PMIC 读，
XNU 侧没有该 transport；RPMh 也没有“读当前 rail 电压”的语义，只有请求/完成。故**不可只读判定**。

需要的 XNU API 层：regulator 框架 + RPMh/BCM 投票（写）或 SPMI controller（缺）。

### 3.3 RPMH

生产里已经有一个真正的 XNU 绑定模块 `yudi_rpmh_xnu.cpp`：它读 ADT apps RSC 几何、映射 DRV
窗口、给出 `YudiRpmhRegOps`。但该头文件自己写明“不安装默认 backend、不加 boot-arg、不加调用点”，
且 `yudi_rpmh_adapter_real_mmio_available()` 恒 0。**ready 谓词是“至少一次真实请求/响应 + TCS
归属”**，请求即写，所以只读永远无法闭合。只读能做的是 TCS 空闲普查（route30 已做过），它回答
“哪些 TCS 现在空闲”，不回答“传输可用”。

需要的 XNU API 层：一个持有提交授权的 ICC/RPMh owner；`yudi_rpmh_xnu_execute()` 已经存在但会写。

### 3.4 ICC

release source/provider 的合同（88 B 拓扑、cmd-db 哈希、会话摘要、poison）已经把“不能伪造”
做进了数据结构，但它们只保证“被喂进来的平台快照一致”，不产生“提交完成”这一事实。
`owner_epoch` 只能由一次真实提交建立；TCS `CMD_STATUS` bit16 `COMPLETE` 只有在提交后才可读，
而且读到别人的 TCS 状态不算本 boot 的完成。故**不可只读判定**。

需要的 XNU API 层：`yudi_rpmh_xnu_execute()`（写）+ 授权持有者 + `yudi_icc_cmd_plan.c` 的命令表。

### 3.5 SMMU

只读审计模块是全仓最完整的只读能力之一：它能读全部 ID、SMR/S2CR、每个 context bank 的
CBAR/CBA2R/SCTLR/TCR/TCR2/TTBR/MAIR/FSR/FAR，并在真机取得过真实读数（ID0=`4c017e18`、
ID1=`40000016`、ID2=`00005511`、24 SMR、NUMCB=22、FDT override 21）。但 ready 谓词是
“**按真机 FDT 装配**且无 fault”：装配是写 SMR/S2CR/CBAR，“无 fault”只有在装配后才是有意义
的事实。审计能回答“哪个 bank/ASID/槽位可用”，这正是装配前的选择依据，但它不是 ready。

另外一个本节新核对的几何事实：SMMU 本体 `0x03da0000+0x40000` **不在** GMU 窗口内
（GMU 窗口末址 `0x3d9f000`），需要单独的 ADT 节点；而 HLOS1 SMMU 时钟 CBCR `0x7000` 在
GMU 窗口内（`+0x2f000`）。

需要的 XNU API 层：IOMMU/DTI 或板级 ArmSMMU provider（缺）。

### 3.6 GMU_PREPARE

这一位按定义就是“prepare 操作本身”：固件加载、GMU 窗口编程、HFI 队列与 ACK 布局。stage5 的
ADT 解析、stage17 的 26 项只读 preflight、stage23 的非 BCL 序列（带 readback、资源保留）已经把
**读得到什么**和**写下去会读回什么**分清楚了，但 ready 需要的是“写成功且 CM3 起来并有 ACK”，
以及 `yudi_gmu31_hfi_prep.c` 的 840 B 表/3 队列在真机的空环状态。故**不可只读判定**。

需要的 XNU API 层：固件加载 + IOMMU/DMAR + 环形内存 + HFI 合同（stage32 属于后续阶段）。

## 4. 下一个真正能闭合的 owner

**结论：CLOCK（`YUDI_GMU31_READY_CLOCK`，`1<<2`）。** 理由按强弱排序：

1. 六位里**只有 CLOCK 的 ready 谓词可以写成“读一个解码值 + 与平台声明目标比较”**。POWER/RPMH/
   ICC 的谓词含投票或提交，SMMU 的谓词含 context 装配，GMU_PREPARE 的谓词就是写操作本身；
   这五位的只读观测再完美也只能是“装配前的事实”，不能是 ready（第 2 节“能否只读闭合”列）。
2. CLOCK 需要的每一个回读点都**已经在 ADT 解析成功的窗口里**：GPUCC `0x03d90000+0xa000` 是
   GMU 窗口 `0x03d68000+0x37000` 的子区间（偏移 `0x28000`）。不需要新 ADT 节点、不需要 DTS
   改动、不需要 `board.toml`，也不需要沿用 `YudiGpuClockProbe.cpp` 的板常量。
3. 它的解码规则和失败情形都可区分：读失败 → `unavailable`；解码 0 Hz → `implausible`；
   与目标不符 → `mismatch`；相符 → `observed`。因此可以“只记录、不开门”（第 5 节）。
4. 它的历史真机读数最完整（GPLL0 locked/voted、两条 RCG 行、抽头频率、只读审计），说明这条
   回读路径在这台机器上至少跑通过一次，而不是纸面推导。

**为什么它现在仍然闭合不了（四条 blocker，任何一条都足以让 bit 保持 0）：**

- 生产没有 clk framework，也没有板级 clk provider；“读哪个时钟、目标是多少”目前只存在于
  诊断脚本的常量与历史日志里，不在任何 owner 模块里。
- 抽头测频（把实测频率当作证据）需要写 GPUCC debug mux/postdiv/CBCR 与 GCC 测量计数器，
  本轮禁止，也不应写进“只读”层。
- “CX 未供电时 GPUCC 是否可读”**没有验证**。若必须先 vote CX（写）才能读，那么 CLOCK 的
  “纯只读”前提不成立，本文件第 5 节的 `unavailable` 就是它的最终结论。
- 即便 CLOCK 报了 1，另外五位仍为 0 → `ready_mask=0x04 != 0x3f` → `prepared=0` →
  stage31 仍以 `rc=-3` 保留。**一位到位不会开门。**

## 5. 只读观测层（本任务可离线实现的部分）

新增 [yudi_gmu31_owner_probe.h](../scripts/yudi-gpu/yudi_gmu31_owner_probe.h)
与 [yudi_gmu31_owner_probe.c](../scripts/yudi-gpu/yudi_gmu31_owner_probe.c)：
一个纯 C、无 libc、无 IOKit、无 MMIO、无原子操作、**无任何可写全局状态**的分类器。

### 5.1 输入不是 ready

```c
typedef struct {
    uint32_t kind;      /* 哪种解码 */
    uint32_t read_ok;   /* 只读访问是否真的完成 */
    uint32_t mask;      /* 非零；哪些位有意义 */
    uint32_t observed;  /* 解码出的观测值 */
    uint32_t expected;  /* 平台声明的期望值 */
} YudiGmu31OwnerFact;
```

调用方给的是“已观测到的只读事实”，而且每种 owner 只接受它自己的 fact kind。今天只有
`YUDI_GMU31_OWNER_FACT_CLOCK_RATE` 一种，其余五位在表里是 `FACT_NONE`：**任何**传给它们的
事实都会被判 `read-only-cannot-close`，即使数值完全吻合。这条规则就是第 4 节结论的可执行形式。

### 5.2 输出只有三态与原因码

| 输出字段 | 取值 | 含义 |
| --- | --- | --- |
| `state[owner]` | `unknown` / `observed` / `unavailable` | `observed` 只表示“一条只读事实读出且与期望相符”，**不表示 ready** |
| `reason[owner]` | `none` / `no-fact` / `read-failed` / `wildcard` / `mismatch` / `implausible` / `kind` / `read-only-cannot-close` | 每个 owner 恒有一个原因 |
| `observed_mask` / `unknown_mask` / `unavailable_mask` | 三个互斥掩码 | 只是分类统计 |
| `readonly_closable_mask` | 今天恒 `1<<CLOCK` | 编译期表拷贝，不是运行时结论 |

没有 `ready_mask`，没有 `prepared`，没有“全观测”布尔量，也没有 reset 入口。`expected==0` 或
`mask==0` 会被判 `wildcard`（与证据绑定拒绝通配符的规则一致），`observed==0` 判 `implausible`
（活着的根发生器不会解码出 0 Hz）。

#### 5.2.1 原因码优先级

分类不是“先到先得”，而是固定优先级；实现顺序即优先级：

| 顺序 | 条件 | 结论 | 适用 owner |
| --- | --- | --- | --- |
| 1 | 该 owner 的允许 kind 是 `FACT_NONE` | `unknown` / `read-only-cannot-close` | POWER、RPMH、ICC、SMMU、GMU_PREPARE（**恒优先**） |
| 2 | 传入 fact 的 kind 与允许 kind 不符 | `unknown` / `kind` | CLOCK |
| 3 | `read_ok == 0` | `unavailable` / `read-failed` | CLOCK |
| 4 | `expected == 0` 或 `mask == 0` | `unknown` / `wildcard` | CLOCK |
| 5 | `observed == 0` | `unavailable` / `implausible` | CLOCK |
| 6 | 掩码后观测值 ≠ 掩码后期望值 | `unknown` / `mismatch` | CLOCK |
| 7 | 其余 | `observed` / `none` | CLOCK |

**为什么 `READ_ONLY_CANNOT_CLOSE` 先于 `READ_FAILED`/`KIND`：** 它描述的是**结构性**阻塞——
该 owner 的 ready 谓词本身含写或不存在的 transport，与这次读得好不好无关。若对五位非闭包
owner 先报 `read-failed` 或 `kind`，读者会以为“换一次更好的读就能闭合”，从而去修读路径，
而真正缺的是写路径/provider。结构原因还跨 boot 稳定、不随硬件状态变化，读级原因在这些 owner
上只是噪声。同理，CLOCK 内部 `kind` 先于 `read-failed`：kind 不符意味着不知道这个数值代表
什么，此时谈“读失败”没有意义；`read-failed` 又先于通配符与不匹配，因为读根本没有完成时，
`observed` 不构成任何观测。

### 5.3 weak 只读 provider seam

```c
int yudi_gmu31_owner_probe_read(YudiGmu31OwnerObservation *out);
```

`__attribute__((weak))` 默认实现：写版本/长度、清 `provided_mask`、返回
`READ_NOT_RUN`、不读任何东西。生产树里**没有任何调用点**，也没有新增 boot-arg。将来平台 provider
若要覆盖它，必须遵守两条：只有在一次只读访问真的完成后才置 `provided_mask` 的对应位；读失败时
保持 `read_ok=0`。这个 seam 没有 ready 输出，因此无法借它上报 ready。

### 5.4 宿主测试覆盖

[test_yudi_gmu31_owner_probe.c](../scripts/yudi-gpu/test_yudi_gmu31_owner_probe.c)
共 12 个用例：全 unknown 不产生 ready；NULL/版本/长度/越界 owner 位；读失败只记原因；两个通配符；
0 Hz；频率不符；错 kind；唯一 `observed` 用例；五个非闭包 owner 逐个拒绝；混合输入与重复观测
字节级幂等；seam 默认 `NOT_RUN`；名称表。每个用例结束都断言 `yudi_gmu31_ready_mask()==0`。

“无任何写回调”由两处保证：API 没有任何回调参数（脚本用正则确认两个生产文件里不存在函数指针
声明），以及测试链接真实的 ready 注册表并断言其 mask 始终为 0。

运行脚本先做两条离线 lint（函数指针、ready 引用），再探测编译器：找不到 `$CC` 时打印
`NOT_RUN: no C compiler` 并以 **77** 退出，与 `run-stage8-tests.sh` 的约定一致，因此接入共享
host 套件时缺编译器只会产生 SKIP，不会把套件打红。`YUDI_OWNER_PROBE_SAN` 可选
`undefined`（默认）/`address,undefined`/`none`；脚本会打印“flag 存在不等于仪表生效”，因为本机
zig 只对 UBSan 生效（第 7 节）。

### 5.5 为什么它仍然不能开门

1. 它不写 ready 注册表，stage5 只认 `yudi_gmu31_ready_mask()`，所以本模块的结论不进入
   `prepared` 判定。
2. 它只有 CLOCK 一种 fact，且 CLOCK 的 `observed` 明确不等于 ready：`observed` 表示“一次回读
   与期望相符”，ready 还要求“这是 owner 自己的初始化路径、并且覆盖 HUB/分支状态”。
3. 它不接任何生产调用点，也没有 boot-arg，因此在真机上不会产生任何新日志或新行为。
4. 门仍然由六位全置决定：`prepared=0` → `rc=-3` → 不进入 gate/CM3/HFI。

## 6. 真机只读回读需要授权的清单（只列，不执行）

以下每一项都需要当次明确授权；本任务一项也没有执行。

1. 构建并刷入带只读 provider 的 `vendor_boot_b` 候选：记录 `sha256sum`、`fastboot getvar
   current-slot/product`、日志到 `logs/device-YYYYMMDD-HHMMSS-*.log`；只写 B 槽。
2. 启动后读取本轮 boot 的 kmsg 行（`yudi-gmu31: platform ...` / `diag ...`），确认 `ready_mask`/
   `prepared` 未变；若新增 owner probe 行，须先有对应代码提交。
3. 只读回读点（32-bit 读，禁止写）：GMU 窗口 `+0x31108`（GDSCR，`PWR_ON`）、`+0x31010/0x31014`
   （XO RCG）、`+0x31318/0x3131c`（GMU RCG）、`+0x313ec/0x313f0`（HUB RCG）、`+0x3111c`
   （AHB CBCR）、`+0x31150`（memnoc_gfx）、`+0x31430`（hub_ahb_div）。
4. 明确禁止：任何 GPUCC 写（含 debug mux/measure/postdiv）、任何 CX vote/GDSCR 写、任何 RSC/TCS
   写、任何 SMMU 写、CM3/HFI、DDR、A 槽、GPT、`userdata`、`unixnu`。
5. 若一次读就导致挂死/重置：只保留最后一次 durable 日志，不重试、不改寄存器再试。
6. 读回后按“readback 是读数、不是 ready”记录：读到的值进 `porting.toml` 证据文本与 §7 表，
   不提升任何 eligibility。

## 7. 验证状态（本轮）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| owner probe 宿主门 | `CC=<cc> bash scripts/yudi-gpu/run-owner-probe-tests.sh` | **rc=0**，12 用例 PASS（`sanitizer=undefined`） |
| 反伪造静态门 | `python3 scripts/yudi-gpu/check-stage31-no-forgery.py` | **rc=0**，5 规则 / 163 个生产文件 |
| 反伪造门的 mutation 证明 | `python3 scripts/yudi-gpu/test-stage31-no-forgery.py` | **rc=0**，15 用例 OK |
| ASan | 同上加 `YUDI_OWNER_PROBE_SAN=address,undefined` | 能编译能跑，但**探针证明本机编译器不强制 ASan**（heap OOB 读未报错），故按 **NOT_RUN** 记，不作为证据 |
| 完整宿主套件 `run-host-tests.sh` | — | **NOT_RUN**：沙箱无 UniXNU 检出、固件缓存；已把新门接入该脚本但未在此运行整脚本 |
| 真实内核构建 / `-force_load` 链接 | — | **NOT_RUN**：无交叉工具链；新模块未进生产归档源清单，故不影响既有链接面 |
| 真机只读回读 | — | **NOT_RUN**：本任务未接触设备 |

host/离线 PASS 不等于真机；`UNKNOWN`、`NOT_RUN`、`0`、idle、readback 是不同事实。

上表的用例数与规则/文件数是该轮**当时**的复核计数，不是当前门状态：反伪造门在
2026-12-21 的当前计数是 13 规则 / 178 个生产文件，`test-stage31-no-forgery.py` 43 用例。

## 8. 未闭合与归属

- CLOCK 的“CX 关闭时 GPUCC 可读性”是硬件问题，需要第 6 节授权后才能回答；在此之前第 5 节只能
  给出 `unavailable`。
- 五个非闭包 owner 的 blocker 都是“缺 provider/transport”，属 S1/S2 的接线范围，不在本文件。
- 本任务未改 `yudi_gmu31_ready.c/.h`、`yudi_gmu31_stage5.c`、`yudi_gmu31_platform_xnu.cpp`、
  任何 patch、DTS、`board.toml`、`unixnu.lock`；未新增 boot-arg；未提升任何 eligibility。
