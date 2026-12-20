# stage31 CX diting 式使能候选（yudi-gmu31-cx-read=2）

本文件记录第二个候选：把原本**只读**的 CX 快照升级为一次 **diting 式 GDSCR 使能 +
回读**。它与只读候选并存，用**同一个 boot-arg 的取值**区分：

| `yudi-gmu31-cx-read` 取值 | 行为 | 模块 |
| --- | --- | --- |
| 缺失 / `0` / `3` / 负数 | 关闭（默认） | 无 |
| `1` | 只读快照（10 个 GPUCC 寄存器） | `yudi_gmu31_cx_read*.c/.h/.cpp` |
| `2` | 使能 + 回读（本文件） | `yudi_gmu31_cx_enable*.c/.h/.cpp` |

用取值而不是新开关，是因为命令行预算不允许新增 switch（见第 9 节）。本分支只做
host/离线验证（不构建镜像、不刷写、不读日志）；该候选随后由维护者在真机执行了一次，
结果、边界与证据引用见第 8 节。

## 1. 范围与红线

| 项 | 本候选 |
| --- | --- |
| 开关 | boot-arg `yudi-gmu31-cx-read` **严格等于 2**；默认关闭；不新增 switch |
| 次数 | 每 boot 至多一次；busy / 超时 / 任何失败都消费掉这一次，不重试 |
| 窗口 | 只用平台解析得到的 GMU 窗口，且必须等于板级 `0x03d68000 + 0x37000`；不新增板级常量 |
| 写入 | **恰好 1 次** 32 位写，偏移 `+0x31108`（= GPUCC `+0x9108`）；没有第二个写点 |
| 映射 | `kIOMapAnywhere \| kIOMapInhibitCache`（可写）；只读候选仍用 `kIOMapReadOnly` |
| 先判后写 | 先读 GDSCR：`bit1 HW_CONTROL==1` → `busy`；否则 `bit31 PWR_ON==1` → `already-on`；否则 `bit0 SW_COLLAPSE==0` → `already-out`。三个已定状态都**零写、零轮询、零延时**，且只读这一次 GDSCR |
| 回读 | ack 成功后先回读 GDSCR，再按只读候选的十项顺序读 10 个寄存器 |
| 超时 | `+0x3153c` bit31 轮询上限 1000 µs；超时 → poisoned、不重试、之后零读零写 |
| 延时上限 | 末次轮询失败后不再延时，故 `delays_us ≤ 1000`（1 µs settle + 999 个间隔） |
| 不改 | `prepared`、`ready_mask`、`missing`、三个 eligibility、`release_ready()`、`platform_prepared()` |
| 不做 | GCC 写、RCG/CBCR/PLL/BCR/GX/GBIF 写、CX ARC vote、ICC/DDR、固件、CM3、HFI、SMMU、collapse/restore |

**安全边界（明示）**：本候选的 XNU glue 是**可写**的，会随 production archive 一起进内核
镜像；它不是"host 才编得出来"的实验代码。镜像里没有任何编译期或链接期限制能阻止那次
store，安全边界**完全依赖 boot-arg 运行时门禁**（`yudi-gmu31-cx-read` 恰好等于 `2`，缺省
关闭）。因此 `board.toml` 的默认命令行必须保持不含该参数；如果将来有人在默认命令行里加上
`=2`，写路径就会在每次启动时执行——这是评审与证据记录的责任，不是代码能兜住的。

代码位置：

- 使能核心 [yudi_gmu31_cx_enable.h](../scripts/yudi-gpu/yudi_gmu31_cx_enable.h)、
  [yudi_gmu31_cx_enable.c](../scripts/yudi-gpu/yudi_gmu31_cx_enable.c)
- XNU glue [yudi_gmu31_cx_enable_xnu.cpp](../scripts/yudi-gpu/yudi_gmu31_cx_enable_xnu.cpp)
- 调用点：`yudi_gmu31_platform_xnu.cpp` 的 `resolve_status()`，紧跟只读候选的调用之后；
  取值 1 时只读 glue 生效、取值 2 时只有本模块生效，因此两条路径互斥

只读核心**一个字节都没改**：它的 `cx-read-write` 反伪造规则、它的 9 个 host 用例和它
"无写回调"的类型都没有变化。使能路径单独成模块，有自己的规则与用例，避免把写能力
带进原本只读的红线。

## 2. 写入掩码：逐位列出

写值是**读-改-写**：`written = (before & ~MASK) | (8 << 12)`，其中
`MASK = bit0 | bits[15:12]`。除这两位以外，其余位与读到的值**逐位相同**（host 用例对
7 个样例逐位断言）。

| 位 | 改动 | 证据等级 | 说明 |
| --- | --- | --- | --- |
| bit0 `SW_COLLAPSE` | `1 → 0` | **E2 真机观测** | vendor `gdsc.c` 编码 `SW_COLLAPSE=BIT(0)`；yudi session `0805B1C1` 清该位后 `0x9108=f8228000`（bit31 由硬件置起） |
| bits[15:12] `CLK_DIS_WAIT` | `0xF → 0x8` | **E1+E2：字段可写已被真机回读证实，取值 8 的语义未在 yudi 证实** | diting `DitingAdrenoClocks.c:110-124` 写 8；yudi stock FDT `qcom,clk-dis-wait-val=<8>`；session `0805B1C1` 单独写该字段得到 `00228001` 并回读 8，使能后仍读到 8。**字段名/取值含义为「diting 派生假设、未在 yudi 证实」** |
| bit1 `HW_CONTROL` | 不变（必须先为 0） | E2 真机观测 | session `4726C479` GDSCR `0x0022f001`，bit1=0；为 1 时本候选只报 `busy` |
| bits[23:16] `EN_*_WAIT` | 不变 | E3 保留 | 仓库内没有 yudi 权威位名，一律按读值保留 |
| bit11 `RETAIN_FF_ENABLE` | 不变 | E2 保留 | stock FDT 有 `qcom,retain-regs`，但本轮**故意不设置**：现有证据不能证明必须设置，保持原值（观测为 0） |
| bit31 `PWR_ON` | 不变（软件不置位） | E2 | 由硬件在使能后置起；软件写 1 会伪造状态，禁止 |

已定状态门禁（不写任何位，只是判定"不用写"）。语义与仓库内既有
`yudi_cx_power.c` 的 `yudi_cx_gdsc_enable()` 一致，但**读取的寄存器不完全相同**：

| 门禁 | 判据 | 结果 | 与 `yudi_cx_gdsc_enable()` 对齐 | 证据等级 |
| --- | --- | --- | --- | --- |
| 硬件占用 | GDSCR bit1 `HW_CONTROL` | `busy` | 该核心返回 `-2`，判据同为 GDSCR bit1 | E2 真机（session `4726C479` bit1=0） |
| 已上电 | **GDSCR** bit31 `PWR_ON` | `already-on` | 该核心返回 `-3`，但判据是 **+0x3153c** bit31，不是 GDSCR | E2 真机（session `0805B1C1` 使能后 GDSCR=`f8228000`，bit31=1） |
| 已出 collapse | GDSCR bit0 `SW_COLLAPSE == 0` | `already-out` | 该核心返回 `-4`，判据同为 GDSCR bit0 | E2 真机（同 session 读 `0022f000` 状态） |

判定顺序为该表自上而下，与 `-2 → -3 → -4` 相同：`0xf822f000` 同时满足"已上电"和
"已出 collapse"，必须报 `already-on`（host 用例固定了这一点）。三条门禁都消费唯一一次
尝试，第二次调用返回 `ERR_REPEAT`。

因此本候选真正"新写"的只有两个字段。CLK_DIS_WAIT 的取值如果有争议，把它改回读值
只需改 `YUDI_GMU31_CX_EN_CLK_DIS_WAIT_VALUE`；host 用例会同时失败，提醒同步改证据文本。

## 3. 为什么同时写 `CLK_DIS_WAIT`

- 任务口径要求"diting 式完整使能序列（含写 0x9108）"，diting 的掩码里包含该字段；
- stock FDT 明确要求 `clk-dis-wait-val=<8>`，而 yudi 实测该字段为 `0xF`，即与 stock
  期望不同（`docs/gpu-acceleration-plan.md` §stage6）；
- 已有单变量实验（session `0805B1C1`）证明写 8 被接受、能保持到 AHB 写之前、collapse
  后能恢复，并且**没有**改变 AHB bit0 立即回读为 0 的现象。因此它既不是"未经验证的
  危险写"，也不能被当作已知根因。

## 4. 轮询上限与理由

| 参数 | 取值 | 证据等级 | 理由 |
| --- | --- | --- | --- |
| 写后 settle | 1 µs | E1 diting 派生 | `DitingAdrenoClocks.c:110-124` 的固定 1 µs，属于序列的一部分 |
| 轮询上限 | 1000 µs | E1+E2 参考值，非标定 | diting 用 1000 µs；yudi 既有 `yudi_cx_gdsc_enable()` 是两轮各 500 × 1 µs（源自 `gdsc-regulator.c` 在 `hw_ctrl` 存在时的二次轮询），且 session `0805B1C1` 在该窗口内成功。**真实硬件延迟仍为 UNKNOWN，1000 µs 不是 yudi 标定值** |
| 轮询间隔 | 1 µs | E2 与既有核心一致 | 沿用 `yudi_cx_gdsc_enable()` 的 1 µs 间隔；diting 的间隔未记录 |
| 轮询次数 | ≤1000 次读 | — | 上限 = 1000 µs / 1 µs |
| 延时总量 | ≤1000 µs | E2 自证（用例） | 1 µs settle + 最多 999 个 1 µs 间隔：**末次轮询失败后不再延时**，所以延时预算不会超过轮询预算；格式器也拒绝 `delays_us > 1000` 的记录 |
| 状态寄存器 | `+0x3153c` bit31 | E2 真机观测 | stock CX GDSC 节点的 `hw-ctrl-addr = 0x3d9953c`（= 窗口 `+0x3153c`），有 `hw_ctrl` 时它是权威供电状态；session `0805B1C1`：`00005ff4 → 80001fe0`，collapse 后 `00001fea` |

超时的处置（本候选的硬规则）：**poisoned**——不 collapse 回滚、不重读、不重试，之后
零读零写，只打一行日志。代价是"写请求已发出但没有 ack"这一状态会保留到本次启动结束；
这是刻意的选择：回滚写本身是第二次未经验证的写，而需求要求超时后零写。

## 5. 行为契约

1. boot-arg 缺失、`0`、`1`、`3`、负数：本模块完全不执行（取值 1 归只读模块）。
2. 平台未给出 GMU 窗口、窗口为 0、或 32 位溢出：不执行、不打印、不建映射。
3. 窗口不能覆盖全部固定偏移 / 未按 4 字节对齐：`ERR_WINDOW`，一次回调都不发。
4. 窗口不等于板级窗口：打印一行 `rejected … expected=…`，不建映射、零回调，并消费尝试。
5. 读 GDSCR 失败：静默失败、消费尝试、不重试。
6. `bit1==1`：打印一行 `busy hw_control=1 writes=0`，零写、零轮询、零延时、零条目读。
7. `bit31==1`：打印一行 `gdscr=0x… already-on pwr_on=1 writes=0`，同样零写零轮询零延时。
8. `bit0==0`：打印一行 `gdscr=0x… already-out sw_collapse=0 writes=0`，同样零写零轮询零延时。
9. 写前读 `+0x3153c` 一次，仅作内部观测、不进入日志。因此写后 `+0x3153c` bit31=1 且
   `polls=1` 只描述写后状态；写前值未打印，**未证明该位由 0 置起**，不构成 ack 跃迁
   证据（W 的支柱是第 12 条的回读 GDSCR bit0 1→0）。
10. 写 GDSCR 恰好一次；写回调报错则 `ERR_WRITE`、不轮询、不重试。
11. delay 1 µs 后轮询 `+0x3153c` bit31：命中 → 继续；1000 次仍未命中 → `timeout
    poisoned`，零后续读。末次失败轮询后不再延时。
12. 命中后回读 GDSCR 一次，再按十项顺序读；任一次读失败 → `read_fail poisoned` 一行，
    不带任何回读值或条目值；若一次状态读都没成功（`polls==0`），该行打印
    `hw_ctrl_final=UNREAD`，绝不打印伪造的 `0x00000000`。
13. 第二次调用：`ERR_REPEAT`，不建映射、不发回调。

固定错误码：`OK=0`、`ERR_INPUT=-1`、`ERR_WINDOW=-2`、`ERR_REPEAT=-3`、`ERR_READ=-4`、
`ERR_SPACE=-5`、`ERR_WRITE=-6`、`ERR_TIMEOUT=-7`。记录契约版本为
`YUDI_GMU31_CX_EN_VERSION=2`（新增 `already-on`/`already-out` 两种已定状态、`UNREAD`
形态与延时上限；版本 1 的记录一律拒绝格式化）。

## 6. 日志样例

```text
yudi-gmu31: cx-enable: window=0x03d70000+0x00037000 rejected expected=0x03d68000+0x00037000
yudi-gmu31: cx-enable: window=0x03d68000 gdscr_before=0x0022f003 busy hw_control=1 writes=0
yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0xf822f000 already-on pwr_on=1 writes=0
yudi-gmu31: cx-enable: window=0x03d68000 gdscr=0x0022f000 already-out sw_collapse=0 writes=0
yudi-gmu31: cx-enable: window=0x03d68000 gdscr_before=0x0022f001 write=0x00228000 hw_ctrl_final=0x00005ff4 polls=1000 timeout poisoned
yudi-gmu31: cx-enable: window=0x03d68000 gdscr_before=0x0022f001 write=0x00228000 hw_ctrl_final=UNREAD polls=0 read_fail poisoned
yudi-gmu31: cx-enable: window=0x03d68000 gdscr_before=0x0022f001 write=0x00228000 readback=0xf8228000 hw_ctrl_final=0x80001fe0 polls=1 enabled
yudi-gmu31: cx-enable: gmu_rcg_cmd=0x00000000
yudi-gmu31: cx-enable: gmu_rcg_cfg=0x00000000
yudi-gmu31: cx-enable: hub_rcg_cmd=0x00000000
yudi-gmu31: cx-enable: hub_rcg_cfg=0x00000000
yudi-gmu31: cx-enable: xo_rcg_cmd=0x00000000
yudi-gmu31: cx-enable: xo_rcg_cfg=0x00000000
yudi-gmu31: cx-enable: ahb_cbcr=0x00000000
yudi-gmu31: cx-enable: memnoc_gfx_cbcr=0x00004220
yudi-gmu31: cx-enable: hub_ahb_div=0x00000000
yudi-gmu31: cx-enable: cx_gdscr=0xf8228000
```

（`enabled` 那行的 `readback` 是硬件真实回读，不是把写入值复制回来——回归用例把
写回调的返回值固定成写入值才使得两者相等；真机若 `readback != write`，就是硬件改了
其他位，按原值记录，不做任何归一化。）

## 7. 判读分层

| 观察 | 能说明 | 不能说明 |
| --- | --- | --- |
| `busy hw_control=1 writes=0` | 该域由硬件控制，本候选确实一个字都没写 | CX 是否上电、时钟状态 |
| `already-on pwr_on=1 writes=0` | GDSCR bit31 已读为 1，本候选零写零轮询 | 该 PWR_ON 是硬件置的还是上次启动遗留；也不等于 clock-ready |
| `already-out sw_collapse=0 writes=0` | GDSCR bit0 已为 0，本候选不需要再拉出 collapse | 域是否真的上电（bit31 仍为 0）、时钟状态 |
| `timeout poisoned` | 写了使能请求，1000 µs 内 `+0x3153c` bit31 未置起 | 是写被拒、被清除、还是需要更长时间；也不等于"CX 一定断电" |
| `enabled` + `hw_ctrl_final` bit31=1 | 按 stock 权威状态位，CX 已上电 | 任何时钟频率、clock-ready、GMU 可访问 |
| 10 项寄存器都可读 | GPUCC 在 CX 上电时可读、总线不挂死。session `50663525` 的实测分布是**8 项读 0**、`memnoc_gfx_cbcr=0x00004220`、`cx_gdscr=0xf8228000`。**同一 session 使能后 `0x911c` 仍为 0，可读不等于 AHB 分支生效** | 时钟在跑、RCG 已编程、GMU 已释放 |
| `readback` 的 bit0=0、[15:12]=8 | 本次写入被寄存器接受 | 该字段的硬件语义 |
| `hw_ctrl_final=UNREAD` | 写已发出，但一次状态读都没有成功，因此不给出状态值 | 该域到底上电没有（`UNREAD` 不是 0，也不是"未上电"） |
| 完全没有 `cx-enable:` 行（取值 2、窗口正确） | 映射失败或写前读失败（静默） | 具体原因 |

## 8. 验证状态（host/离线 + 一次真机执行）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 只读核心用例（回归） | `run-cx-read-tests.sh` | **rc=0**，9 用例 PASS |
| 使能核心用例 | 同上 | **rc=0**，13 用例 PASS：写次数=1、偏移=`0x31108`、值精确、窗口外零写、`busy`/`already-on`/`already-out` 零写零轮询零延时、超时 1000 次且延时 ≤1000、`UNREAD` 读失败、poison 后 `ERR_REPEAT` |
| 只读 glue 场景（回归） | 同上 | **rc=0**，13 场景 PASS |
| 使能 glue 场景 | 同上 | **rc=0**，17 场景 PASS：取值 1/0/3/负数都不映射；`busy`/`already-on`/`already-out` 窗口逐字节不变；`timeout` 只一行、延时合计 1000 µs；`enabled` 11 行且窗口只有 GDSCR 与状态字变化 |
| mutation（只读，回归） | 同上 | **rc=0**，8/8 KILLED |
| mutation（使能） | 同上 | **rc=0**，20/20 KILLED |
| 反伪造门 | `check-stage31-no-forgery.py` | **rc=0**，13 规则 / 178 文件 PASS（2026-12-21 复核计数；撰写时为 9 规则 / 172 文件）；`cx-read-write` 仍只覆盖只读模块，`cx-enable-write`（唯一允许的 store 在 `write32_mapped()` 内）与 `cx-enable-order`（HW_CONTROL 判定必须在写之前）继续成立 |
| 反伪造门 mutation | `test-stage31-no-forgery.py` | **rc=0**，43 用例 OK（2026-12-21 复核计数；撰写时为 33 用例） |
| stage31 link 用例 | `test-stage31-diag-link.py` | **rc=0**，含/不含 `yudi_gmu31_diag.o` 两向都成立 |
| stage31 wiring | `run-stage31-wiring-tests.sh` | **rc=0**（UBSan；ASan NOT_RUN） |
| board archive | `run-board-archive-tests.sh` | **rc=0**（UBSan；ASan NOT_RUN；arm64 PASS） |
| 证据一致性 | `check-evidence-consistency.py` | **rc=0** |
| arm64 门 | `run-cx-read-tests.sh` 内 | **PASS**：两个核心各自 arm64 Mach-O、无可写数据段；只读 7 个导出、使能 4 个导出，使能核心的未定义符号只有只读表 4 个 |
| 预算 | `check-yudi.py` 的算法 | 仓库默认当前 **957/43/54**（2026-12-21 复核）；撰写时为 **932/68/53**（未改 `board.toml`），本地方案 B 撰写时 **920/80/53**（取值 1 与 2 字节数相同，按当前默认须重算） |
| 真机执行（写入 + 回读） | 维护者本地 `python3 scripts/read-yudi-log.py --serial 5329c7f4 --partition unixnu --output logs` | **已执行一次**：session `50663525-2FD9-42C8-A1BC-6A428DCA002A`（2026-12-20），写 `0x9108`（窗口 `+0x31108`），回读 GDSCR=`0xf8228000`（bit0 1→0，这是 W 的支柱）；写后 `+0x3153c` bit31=1 且 `polls=1`，但写前值未打印、未证明跃迁；结果 `enabled`。该次证据与全部哈希只记在 `porting.toml` gpu 区的 W 档 device 条目和 `docs/evidence-index.md` 的 W 行，本文不复制哈希表 |
| 真实内核链接 / `-force_load` | — | **NOT_RUN**：沙箱无 `xcrun`、UniXNU 检出与 XNU 树 |

真机那次只证明**写被接受并回读**：支柱是 GDSCR 回读 `readback=0xf8228000`（bit0 1→0）；
写后 `+0x3153c` bit31=1 且 `polls=1`，但写前值未打印，**未证明该位由 0 置起**，不构成
ack 跃迁证据。它不证明任何时钟频率或 clock-ready，不证明 CM3 释放、FW_INIT_RESULT 或
HFI INIT/ACK；`CLK_DIS_WAIT=8` 的取值语义仍未在 yudi 证实；该次写入没有回滚写，
不可回滚。host/离线 PASS 不等于真机；`UNKNOWN`、`NOT_RUN`、`0`、idle、stable read、
readback 是不同事实。`hw_ctrl_final` bit31=1 只表示"按权威状态寄存器，该域已上电"，
不是 ready。

### 8.1 S5 复核意见的关闭情况

| 编号 | 意见 | 本轮改动 | 落点 / 断言 |
| --- | --- | --- | --- |
| M1 | 缺两条既有守卫：`bit31 PWR_ON==1` 应报 `already-on`、`bit0==0` 应报 `already-out`，都要零写零轮询并消费尝试 | 在读 GDSCR 之后、写之前按 `busy → already-on → already-out` 顺序加两条门禁，各打印一行带 `gdscr=` 原值 | 核心 `yudi_gmu31_cx_enable.c`；用例 `test_already_settled_gates`（6 个样例：`0xf822f000`、`0xf822f001`、`0xf8228000`、`0x0022f000`、`0x00228000`、`0x00000000`）；断言 `writes/polls/delays == 0`、`reads == 1`、二次调用 `ERR_REPEAT`；与 `yudi_cx_gdsc_enable()` 的 `-3/-4` 对齐说明见第 2 节表 |
| m1 | 轮询读失败时 `hw_ctrl_final` 不应打印 `0x00000000` | `polls==0`（无任何成功的状态读）时打印 `hw_ctrl_final=UNREAD`；格式器拒绝 `polls==0` 却带非零 `hw_ctrl_final` 的记录 | 用例 `test_read_fail_status_form`（首轮询读失败 → `UNREAD`、`delays==1`；ack 后回读失败 → 仍打印真实 `0x80001fe0`）；`strstr(block,"0x00000000")==NULL` |
| m2 | 文档 §7「十项寄存器可读」需补 AHB 分支未生效的限定 | 该行加"同一 session `0805B1C1` 使能后 `0x911c` 仍为 0，可读不等于 AHB 分支生效" | 本文第 7 节 |
| m3 | 末次轮询失败后不应再延时，`delays_us` 不得超过 1000 | 轮询循环内 `poll + 1u < LIMIT` 才延时；格式器拒绝 `delays_us > 1000` | 用例断言 `delays_us == 1000`（1 settle + 999 间隔）与 `fake.delays == 1000`；mutant N14 专门验证多延时一次会被杀 |

## 9. 用户本地执行步骤（分支不执行设备操作；本轮已由维护者执行一次，结果见第 8 节）

**预算（未放宽）**：命令行 < 1000 B、余量常设门槛 ≥ 40 B（2026-12-20 由 50 B 调整，当前
957/1000 B、43 B free）、switch 数不增。撰写时仓库默认是
932 B / 68 B free / 53 switches；把 `yudi-gmu31-xnu=1` 与 `yudi-gmu31-cx-read=2` 都加上
会变成 970 B / 30 B free / 55 switches，**违反规则**。因此沿用只读候选的方案 B：本机构建时
只用两条诊断换取空间：

| 组合 | 字节 | 余量 | switch |
| --- | --- | --- | --- |
| 仓库默认（撰写时，未改 `board.toml`） | 932 | 68 | 53 |
| 本地：删 `offline-mobile-graphics-client=1`、`yudi-ufs-bench=1`；加两条 | **920** | **80** | **53** |
| 本地：同上但取值写 `=2` | **920** | **80** | **53** |

上表的绝对字节按撰写时的 932 B 默认测得。2026-12-20 起 board 默认含 `yudi-gmu31-clock-write=0`，
当前是 957/1000 B、43 B free、54 switches，套用前须按当前默认重算。

操作（全部只在本机，不提交 `board.toml`）：

1. 在 `board.toml` 的 `payload.kernel_args` 中删除上面两条诊断，加入
   `"yudi-gmu31-xnu=1"` 与 `"yudi-gmu31-cx-read=2"`；跑 `python3 scripts/check-yudi.py`
   确认 `920/1000 B (80 B free)` 且仍是 53 个 switch。若换用别的诊断项替换，必须给出
   同等或更大的字节节省并保持常设 ≥40 B 余量（2026-12-20 由 50 B 调整，当前 957/1000 B、
   43 B free）。
2. **构建**：`scripts/dev/build-all.sh`，产物在 `OUT_ROOT`
   （`/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi`）：`vendor_boot/vendor_boot.img`、
   `boot/boot.img`。核对 `payload/payload.json` 含 `native-ufs-root-partition=unixnu`、
   `data-persist=2`、`log=1`、唯一一处 `yudi-gmu31-cx-read=2`，且**不含** `data-reset=1`。
3. **刷写**：只写 `vendor_boot_b`（先 `sha256sum` 记录、`getvar current-slot`），
   `set_active b`，再 `fastboot boot $OUT_ROOT/boot/boot.img`——每个写/切换/启动动作
   都要单独授权。
4. **看日志**：

   ```sh
   grep -n 'yudi-gmu31:' logs/<本轮 kmsg-early.txt>
   ```

   本候选的相关行是 `yudi-gmu31: cx-enable:`：单行 `rejected` / `busy` / `already-on` /
   `already-out` / `timeout poisoned` / `read_fail poisoned`（可能带 `hw_ctrl_final=UNREAD`），
   或 `enabled` 的 1 行汇总 + 10 行条目。看到 `already-on` 说明 GDSCR bit31 已是 1，本次没有
   写；看到 `already-out` 说明 bit0 已是 0；两者都不是"本候选成功使能"。以及同轮
   `yudi-gmu31: platform …` 行（确认 `ready_mask`/`prepared` 未变）与
   `yudi-gmu31: cx-read:`（取值 2 时**不应**出现）。
5. **回滚**：`git checkout -- board.toml` 恢复改动并重建；读日志按既有流程切回 A 槽 +
   root recovery。若出现挂死/复位：保留最后一次 durable 日志，**不重试、不改寄存器再试**，
   把 session 与最后一行记入 `porting.toml` 证据文本。

判读按第 7 节分层记录，不提升任何 eligibility。

## 10. 未闭合与归属

- `CLK_DIS_WAIT` 的**取值含义**仍是 diting/stock-FDT 派生假设；本次只证明了字段可写、
  可回读、可保持。
- 1000 µs 上限不是 yudi 标定值；如果真机 timeout，下一步应先做只读时间序列，而不是
  直接放大上限或加回滚写。
- 超时后的"写请求已发出但未 ack"状态没有回滚，这是需求约束下的刻意选择。
- GCC `0x81004` bit0 的 diting 平台前置**未纳入本候选**：`resolve_status()` 只有 GMU
  窗口，没有 GCC 窗口；且 session `55EC11C7` 已读到 `gcc_gpu_cfg_ahb=1`。若确认要写，
  必须另开候选并先取得 GCC 窗口的板级证据。
- 真机执行已发生一次（session `50663525`，写入 + 回读，见第 8 节与 `porting.toml` 的
  W 档记录）；真实内核构建与 `-force_load` 链接仍未由本分支执行（NOT_RUN）。
- 本候选不改任何 eligibility：

  | 项 | 位置 | 判定 | 证据等级 | 结论 |
  | --- | --- | --- | --- | --- |
  | `prepared` / `ready_mask` / `missing` | `yudi_gmu31_stage5.c` 等 | 未改动 | — | 仍 fail-closed |
  | 三个 eligibility / `release_ready()` | 所有权模块 | 未改动 | — | 仍为 0 |
  | CX 上电判定 | `+0x3153c` bit31 | 新观测通道 | E2（历史 session） | 不是 clock-ready |
