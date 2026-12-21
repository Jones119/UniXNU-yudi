# stage31 时钟写入：首个真机 W 会话判读

基线：`main @ 17ccb172d5f52b8254212ae1925459dbdf7d5778`。工作分支
`s0/stage31-clock-write-device-evidence`。本文记录会话
`4E0F82A5-7B9B-4624-952B-88CC59E7760C` 的判读，即默认关闭候选
`yudi-gmu31-clock-write` 第一次在真机上完整跑完的写入序列。设计与裁定见
[gpu-stage31-clock-write-design.md](gpu-stage31-clock-write-design.md)，实现见
[yudi_gmu31_clock_write.h](../scripts/yudi-gpu/yudi_gmu31_clock_write.h) /
[yudi_gmu31_clock_write.c](../scripts/yudi-gpu/yudi_gmu31_clock_write.c)。

本文只做判读与对账：不改代码、不改 `board.toml`、不改 DTS、不改任何 patch，也不改动
`porting.toml` 里已有条目的数值、等级或结论。三个 eligibility 与 `release_ready()`
在本轮仍为 0。

## 0. 一页结论

| 问题 | 结论 |
| --- | --- |
| 写入序列跑完了吗 | 跑完：`outcome=done`、`keep_cx=0`、无 `stopped` 行、无第二次尝试 |
| 是否为 W | 是。S1 的同寄存器回读与 S2/S3 的 CFG 回读都等于写入值，写入路径在真机上执行并被回读 |
| 证明了频率吗 | 没有。`BRANCH_HALT_DELAY` 无 ready 位，任何请求位都只证明「请求已发出」 |
| 证明了 clock-ready 吗 | 没有。`ready=0 report=0` 不变，条件 6 仍为 `unknown(write-required)` |
| 证明了 CM3/HFI/stage32 吗 | 没有。本轮无 CM3 释放、无 `FW_INIT_RESULT`、无 HFI INIT/ACK、无 stage32 调用 |
| `prepared` 变了吗 | 没有。同 boot 的平台行仍为 `missing=0x3f00 ready=0x0 prepared=0` |
| `0x913c/0x9144/0x9148` 是本候选使能的吗 | 不是。三者在 S4 之前 bit0 已为 1，本步对其零写 |
| S5 的清理「已验证」吗 | 谓词通过（`state=done`），但清理后的值没有打印，不能当值级回读引用 |
| 本轮唯一未闭合的写值 | `0x911c` 的写入值不在记录里（`s4` 行打印写前采样） |

## 1. 会话事实

| 项 | 值 |
| --- | --- |
| session | `4E0F82A5-7B9B-4624-952B-88CC59E7760C`（新会话，不是 `73EB5288`/`50663525`/`A532DE72`/`3C99CBED`/`6D0B910D`） |
| header | magic `YUDILOG1`、version 2、sequence 109、`reason=early` |
| stream | 333029 字节；`ring_overruns=0 dropped=0 overflow=0` |
| snapshot | block 4096；日志含 14 行 display（维护者计数口径，匹配规则未随记录转述） |
| 镜像（kernel） | `3f350738a263a185bdbd9a6a6634838fc21ed5b86de8e78cadaa631c01a0acfc` |
| 镜像（boot） | `dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a` |
| 镜像（vendor_boot） | `9418b0a47209bbcba4050cf8a0e6e9a4aa5962a9fa71115817999c14f4c74913` |
| 构建基线 | `main @ 17ccb17` + 维护者本地未提交的 `board.toml` 改动 |

本地 `board.toml` 改动（未提交、不入库）：删 `offline-mobile-graphics-client=1`、删
`yudi-ufs-bench=1`、`yudi-gmu31-clock-write=0` 改 `=1`、新增 `yudi-gmu31-xnu=1` 与
`yudi-gmu31-cx-read=2`。

| boot-arg 账 | 字节 | 余量 | switch |
| --- | --- | --- | --- |
| 本轮实跑命令行（本地改动） | 945 | 55 B | 54 |
| 仓库默认（`17ccb17`，`scripts/check-yudi.py`） | 957 | 43 B | 54 |

switch 数持平（54 → 54），余量高于常设 ≥40 B 门槛；仓库 `board.toml` 一个字节未动，本文
只把这两组数字并列记录，不用本地值替换仓库值。

同 boot 的先后顺序：

| 行 | 时刻 | 内容 |
| --- | --- | --- |
| 平台行 | 240.068025 s | `yudi-gmu31: platform owner-not-ready core=ok missing=0x3f00 ready=0x0 prepared=0` |
| CX 使能 | 240.104393 s | `cx-enable` 的 GDSCR 存储 |
| 时钟写入 | 240.697207 s | `clock-write` 块 |

由此可知序列是在 CX 使能**之后**执行的（晚 0.593 s），不是之前。

## 2. 判读表

| # | 日志/记录项 | 值 | 判定 | 证据等级 |
| --- | --- | --- | --- | --- |
| 1 | `clock-write` 头行 | `outcome=done`、`keep_cx=0` | 五个步骤全部完成或已满足；没有停止、没有重试、不需要保留 CX | E2（真机 W） |
| 2 | `reads` / `writes` / `delays_us` | 43 / 10 / 22 | 与代码路径逐项吻合；唯一未定项是两个 UPDATE 轮询的次数分配（§3.4） | E2（真机计数）+ E1（代码路径） |
| 3 | S1 `gcc_62000` | 前 `0x00e0257f` → 写 `0x00e1257f` → 回读同值 | 只有 bit16 被请求并保持；bit15 未动（两值之差恰为 `0x10000`） | E2（写 + 同寄存器回读） |
| 4 | S2 `gmu_rcg` | CFG 写 `0x00100602`，回读等于行值；`cmd_after=0x00000002` | UPDATE 自清、ROOT_EN 保留到 S5 | E2（写 + 回读） |
| 5 | S3 `hub_rcg` | CFG 写 `0x00100603`，回读等于行值 | 同上 | E2（写 + 回读） |
| 6 | S4 `states=2,2,2,1` | `0x913c/0x9144/0x9148` = ALREADY，`0x911c` = DONE | 前三者写前 bit0 已为 1，本步零写；本轮 S4 唯一被写通道是 `0x911c` | E2（真机状态）+ E1（`writes=10` 反证） |
| 7 | S5 `root_en gmu=0x2 hub=0x2`、`state=done` | 清理前两个 CMD 都持有 ROOT_EN | 谓词通过；清理后的值未打印（§7） | E2（谓词）／清理后值：NOT_RECORDED |
| 8 | `clk-read-ext` | `stable=0x7 changing=0x0 read-failed=0x0 unread=0x0` | 三项各 3 次采样一致；写前基线是稳定读 | E2（只读） |
| 9 | `cx-read` | 计数 0 | `yudi-gmu31-cx-read=2` 只选了 cx-enable 分支，值 1 的只读路径没有运行 | E2（门控计数） |
| 10 | 平台行 | `missing=0x3f00 ready=0x0 prepared=0` | 平台仍未 prepared；本轮不改变任何 owner 状态 | E2（只读） |

补充一条纠正：本轮 `cx-enable` 不是「本 boot 唯一写路径」——`clock-write` 另有 10 次存储。
把 `cx-enable` 当唯一写路径的措辞只对 `A532DE72` 那一类只读 boot 成立。

## 3. 三账对账（reads / writes / delays）

### 3.1 writes = 10（完全确定）

| 步骤 | 存储 | 明细 |
| --- | --- | --- |
| S1 | 1 | GCC `0x62000` 补 bit16 |
| S2 | 3 | ROOT_EN、CFG、UPDATE |
| S3 | 3 | ROOT_EN、CFG、UPDATE |
| S4 | 1 | 仅 `0x911c`（前三通道 ALREADY 零写） |
| S5 | 2 | 两个 RCG 各清一次 ROOT_EN |
| 合计 | **10** | 与 `writes=10` 一致；两项观测把这个分解固定下来：S1 确实写过（`0x00e0257f→0x00e1257f`），且 S4 的 `states=2,2,2,1` 表明只有 `0x911c` 被写 |

`0x911c` 这一次被写，也由总数反证：若 S4 写了两个通道，总数会是 11。

### 3.2 reads = 43（分解到「固定部分」+「轮询部分」）

| 组成 | 读次数 | 依据 |
| --- | --- | --- |
| already-on 探测 | 2 | GX GDSCR + CX HW_CTRL，任何门之前 |
| G1–G8 门 | 13 | 5 GCC（MODE/L/ALPHA/USER_CTL/VOTE）+ 2 RCG CMD + 2 只读分频器 + 4 CBCR |
| S1 | 2 | 写前 + 写后回读 |
| S2 | 4 | cmd、cfg、cfg_after、cmd_after |
| S3 | 4 | 同上 |
| S4 | 8 | 4 个写前采样 + 3 个 ALREADY 通道各 1 次 CLK_OFF 采样 + `0x911c` 的 1 次写后采样；其中前 4 次与最后 1 次是非轮询读，3 次是轮询读 |
| S5 | 4 | 清理前两个 CMD + 清理后两个 CMD |
| 小计（非轮询） | **34** | 2 + 13 + 2 + 4 + 4 + 5（S4 只算 4 个写前采样与 1 个写后采样）+ 4 |
| ROOT_OFF 轮询 | 2 | S2、S3 各 `root_polls=1`（维护者读数） |
| UPDATE 轮询（合计） | 4 | S2 与 S3 的 UPDATE 轮询读之和 |
| S4 ALREADY 通道轮询 | 3 | 三个 already 通道各 1 次 CLK_OFF 采样 |
| 合计 | **43** | 34 + 2 + 4 + 3 = 43，与 `reads=43` 一致 |

### 3.3 delays_us = 22（分解到「定值」+「间隔」）

| 组成 | µs |
| --- | --- |
| S1 `BRANCH_HALT_DELAY` 固定 settle | 10 |
| S4 `0x911c` 固定 settle | 10 |
| 两个 UPDATE 轮询间隔（每次 1 µs） | 2 |
| 合计 | **22** |

由于 S4 那 3 次 ALREADY 通道轮询各自只读 1 次就结束（无间隔），2 µs 只能来自两个 UPDATE
轮询：`{2,2}` 分配给出 1 + 1，`{3,1}` 分配给出 2 + 0，两者都等于 2。

### 3.4 未定部分（必须写明）

43 与 22 都不指定 GMU 与 HUB 的 UPDATE 轮询各自读了几次，只把它们的**总数**固定为 4：
`{2,2}` 与 `{3,1}` 两种分配（以及对称的 `{1,3}`）都与 43/22 相容。真要逐项固定，需要
`s2`/`s3` 行里的 `update_polls` 两个值；本文不猜这两个数字，只记录它们之和为 4。

### 3.5 `root_polls=1` 不是 halt 握手证据

S2 的 `cmd=` 已经显示 ROOT_OFF=0，所以置 ROOT_EN 之后第一次轮询读到的 0 是**同一位的再读**，
不能当作「ROOT_EN → ROOT_OFF 归零」的握手。设计文档 §3.3 S5 已规定 `ROOT_OFF` 在清 ROOT_EN
之后不作谓词，本轮也据此不使用它。

## 4. 不能主张项

| 禁止主张 | 原因 |
| --- | --- |
| 任何频率（GMU 200 / HUB 150 / 父源实测） | 条件 6 仍是 `unknown(write-required)`；CFG 是配置不是频率 |
| clock-ready 位或 `ready=1` | `ready=0 report=0` 不变，生产者的六条全真上报从未被调用 |
| CM3 释放、`FW_INIT_RESULT`、HFI INIT/ACK | 本轮没有 firmware、没有 CM3、没有 HFI 写 |
| stage32 | 未调用；stage32 仍 `unwired` |
| `prepared=1` | 平台行仍是 `prepared=0`、`missing=0x3f00` |
| 三个 eligibility 或 `release_ready()` 非 0 | 证据未闭合，保持 0 |
| S5 清理后的回读「已验证」 | 清理后的值没有打印（§7） |
| `0x911c` 的写入值 | `s4` 行打印写前采样，写值不在记录里 |
| `0x913c/0x9144/0x9148` 由本候选使能 | 三者在 S4 之前 bit0 已为 1，本步对其零写 |
| 把 cond5 的 bit31 变化记成 clock-write 的写入结果 | 因果 UNKNOWN（§5） |

另：S1 的同寄存器回读证明的是「请求位被保持」，不是「该父源分支在跑」；`BRANCH_HALT_DELAY`
没有可轮询的就绪位。

## 5. CLK_OFF bit31 的状态位变化与因果 UNKNOWN

| 事实 | 记录 |
| --- | --- |
| 同一 CBCR 偏移上 `CLK_OFF`(bit31) 在 `clk-ready` 快照读到 1，在同一 boot 的 S4 写前采样读到 0 | 两次采样之间发生了 1 → 0 |
| 两处都不掩码 bit31 | 读的是整个字，差异不是掩码或字段抽取造成的 |
| 偏移相同 | 同一个寄存器 |
| 期间存在多次存储，但没有一次指向这三个通道 | S1/S2/S3 在同一区间共写 7 次（GCC `0x62000` 一次，GMU 与 HUB 各 ROOT_EN/CFG/UPDATE 三次），cx-enable 另写一次 GDSCR；这些存储都不指向 `0x913c/0x9144/0x9148`，S4 对它们也是零写（`states=2,2,2`） |
| 因果 | **UNKNOWN**。`CBCR_CLK_OFF` 由 1→0 不能归因于上述任何一次存储，也不能记成 clock-write 的写入结果，还不能仅凭一次序列记成「CX 使能导致 CLK_OFF 清零」 |

历史记录里 `0x911c` 的「bit0 不保持」都来自 CX 使能**之后**的写-回读，而 `A532DE72` 的
`EN=1 且 CLK_OFF=1` 来自 CX **折叠**期的只读快照。本轮补上的是第三种时间点：CX 使能之后、
本序列写入之前的同一批通道读数。它仍然只有一个 boot，可重复性未确立。

## 6. cond5 的标签顺序注意事项

`clk-ready` 的条件 5 行把偏移列在标签里，把值按读顺序列在 `value=` 里，两者顺序**不同**：

| 位置 | 顺序 |
| --- | --- |
| `reg=` 标签 | `win+0x0003111c` → `0x0003113c` → `0x00031144` → `0x00031148` |
| `value=` 值 | `0x3113c` → `0x31144` → `0x31148` → `0x3111c`（即读取顺序 `0x913c → 0x9144 → 0x9148 → 0x911c`） |

原因在代码：标签是固定的契约字符串
（[yudi_gmu31_clock_ready.c:18](../scripts/yudi-gpu/yudi_gmu31_clock_ready.c)），而值按
`kReadOffsets` 的读顺序打印（[yudi_gmu31_clock_ready.c:79-89](../scripts/yudi-gpu/yudi_gmu31_clock_ready.c)）。

后果与用法：

1. 任何把第 i 个标签和第 i 个值逐位配对的做法都会错位，尤其会把 `0x911c` 的值读成第一个值。
2. 因此 `A532DE72` 的 cond5 值（`0x80002221, 0x80000001, 0x80000001, 0x00000000`）必须先按
   读顺序还原成 `0x913c/0x9144/0x9148/0x911c`，才能与本轮 S4 的四个写前采样比较。
3. v2 候选已把 design 文档 §1.1 的 `cond=5 branches` 行改为按读顺序
   `0x913c → 0x9144 → 0x9148 → 0x911c` 列出（本轮文档修订，非上机结论），
   标签契约本身不变（§6）。

## 7. S5 的观测缺口

`s5` 行打印的是 `s5_gmu_cmd` / `s5_hub_cmd`，两个值都是**清理前**的 CMD 快照
（[yudi_gmu31_clock_write.c:1244-1254](../scripts/yudi-gpu/yudi_gmu31_clock_write.c)）；清理后的
两个读只参与谓词，没有进入结果结构，也就无法被格式化。

| 项 | 现状 |
| --- | --- |
| 清理前 `root_en` | `gmu=0x2`、`hub=0x2`：两个 RCG 都持有 ROOT_EN（与 `writes=10` 里的 S5 两次清写一致） |
| 清理后 `ROOT_EN`/`UPDATE` | 谓词通过（`state=done`），但**值不可引用**；记录里没有这两个数 |
| `ROOT_OFF`（清理后） | 既不打印也不作谓词（设计文档 §3.3 S5） |

所以「S5 清理后回读已验证」这句话缺少值级支撑：能说「谓词通过」，不能说「读到 `0x0`」。
若要把这一项升级成值级证据，需要让格式器打印清理后的两个 CMD（代码改动，不在本任务范围）。
v2 候选已完成该改动（`s5 root_en_after gmu=… hub=… state=…`，清理前改名
`root_en_before`），但只在 host 侧验证，**未上机**，因此本节结论仍是本次会话的事实。

## 8. 本次验证与未跑项

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 证据一致性 | `python3 scripts/yudi-gpu/check-evidence-consistency.py` | **rc=0**：12 device 条目、0 committed artifact、1 pending artifact、12 pending image、12 唯一 reference |
| 证据一致性负例 | `python3 scripts/yudi-gpu/test-check-evidence-consistency.py` | **rc=0**：非零拼写 6 例全部被拦、零拼写 5 例被接受、image 守卫 11 例通过 |
| boot-arg 预算 | `python3 scripts/check-yudi.py` | `kernel args: 957/1000 B (43 B free)`、54 switches；**rc=1**，原因是沙箱缺 `.cache/firmware/yudi-stock/`、Data seed、DTB 与 trust bundle 等本地输入（与 `main @ 17ccb17` 同一既存失败，不是本次改动引入） |
| 真实内核构建 / 刷写 / 上机 / 读日志 | — | **NOT_RUN**（本分支）：全部设备步骤由维护者执行，本分支不重复它们 |
| S5 清理后的值 | — | **NOT_RECORDED**（§7，谓词通过但两个值未打印） |
| `0x911c` 的写入值 | — | **NOT_RECORDED**（§4，未打印） |
| 该次 1 → 0 变化的可重复性 | — | **NOT_RUN**（只有一个 boot） |

## 9. 未闭合

1. §3.4：GMU 与 HUB 两个 UPDATE 轮询的次数分配未定（`{2,2}` 与 `{3,1}` 都与 43/22 相容，
   总数固定为 4）；需要 `s2`/`s3` 行的 `update_polls` 才能逐项固定。
2. §5 的 bit31 1 → 0 变化只有一个 boot 的一次观测，机制与可重复性都未证。

### 9.1 已修（v2 观测增强候选，host 验证、未上机）

| 原未闭合项 | v2 改动位置 | 状态 |
| --- | --- | --- |
| `0x911c` 的写入值与写后采样未打印 | `s4` 行改为每通道 `branch_<off>_before=… write=… after=…` | 已修（host 用例覆盖） |
| S5 清理后两个 CMD 值不可引用（§7） | 新增 `s5 root_en_after gmu=… hub=… state=…`，清理前改名 `root_en_before` | 已修（host 用例覆盖） |
| cond5 标签顺序问题（§6） | design 文档 §1.1 表改为按读顺序 `0x913c → 0x9144 → 0x9148 → 0x911c` | 已修（文档） |

同一候选另外补了两项观测：`done`/`already-on`/`gate` 三种 outcome 都打印
`gates gate_read_mask=… gcc_mode=… gx_gdscr=… cx_hw_ctrl=…` 门禁快照（未读位 `UNREAD`），
写序列结束后用同一只读探针
再打一行 `phase=post-write` 的 `clk-ready` 复检（`cond6` 仍 `UNKNOWN(write-required)`，
`report` 必然仍为 0，行内已注明这是观测而非写入失败）。两者都不改写入次数/顺序/掩码/门禁判定，
也不改 `ready_mask`/`prepared`/`missing`/三个 eligibility/`release_ready()`。

## 10. 引用

- 设计与裁定：[gpu-stage31-clock-write-design.md](gpu-stage31-clock-write-design.md)
- 只读前置观测：[gpu-stage31-clock-ready.md](gpu-stage31-clock-ready.md)、
  [gpu-stage31-clock-read-ext.md](gpu-stage31-clock-read-ext.md)
- CX 使能：[gpu-stage31-cx-enable.md](gpu-stage31-cx-enable.md)
- 证据索引：[evidence-index.md](evidence-index.md)
- 实现：[yudi_gmu31_clock_write.h](../scripts/yudi-gpu/yudi_gmu31_clock_write.h)、
  [yudi_gmu31_clock_write.c](../scripts/yudi-gpu/yudi_gmu31_clock_write.c)、
  [yudi_gmu31_clock_write_xnu.cpp](../scripts/yudi-gpu/yudi_gmu31_clock_write_xnu.cpp)
