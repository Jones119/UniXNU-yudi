# 阶段 31 最小诚实路径（ADT 可观测 + 反伪造门）

本文件记录 2026-12-19 之后阶段 31 的执行范围、可观测性契约、六个 owner 的依赖链，
以及“不得伪造上报”的可执行验收条件。基线：`main @ 250f55a0`（tree `c0d1db8a`）。

## 1. 本期范围与不变量

| 项 | 本期取值 | 说明 |
| --- | --- | --- |
| `prepared` | **0** | `platform_prepared()` 恒 0；没有任何 owner 上报 ready |
| stage31 结果 | **`rc=-3`**（`ERR_NOT_PREPARED`） | 真机预期仍是 fail-closed，不是回归 |
| CM3 释放 | 不执行 | `stage31_request()` 未实现，返回 -1 |
| HFI INIT | 不执行 | `stage32_inputs()` 未实现，返回 -1 |
| ready mask | 0 | 六位全部缺失，`ready_required=0x3f` |
| boot-arg | 不新增、不改默认 | 只有既有的 `yudi-gmu31-xnu`，缺省关闭 |
| eligibility ×3、`release_ready` | 保持 0 | 本文件不构成任何证据等级提升 |
| stage40 只读语义 | 不变 | 未触碰 census/board 注册路径 |

本期只做三件事：ADT 解析结果可观测、日志一次发射、反伪造静态门；再加一份本文件。
不改 DTS、pin、`board.toml`、`unixnu.lock`，不做任何 MMIO/CM3/HFI/DDR/SMMU 写。

## 2. 真机已知事实（2026-12-19）

在 `yudi-gmu31-xnu=1` 下本次启动得到：

```
yudi-gmu31: platform core core=gmu-node-missing missing=0x0 ready=0x0 prepared=0
stage31 rc=-3 retained=1 stage32=unwired
```

即：五个 `unixnu,adt-name`（`gpu`/`gpu-rscc`/`gmu`/`gmu-pdc`/`gmu-ao`）一个都没匹配上，
stage5 连窗口都没读到，`prepared=0`，stage31 以 `-3` 保留、不重试。
ADT 白名单补丁（`unixnu,adt-name`、`firmware-name`、`unixnu,clock-names`、
`unixnu,power-domain-names`）已入库；本节保留为“补丁前”的历史事实，2026-12-20 的真机重验
见 §7.1（五节点与五类属性全部命中，失败点前移到 owner 未就绪，`prepared` 仍 0）。

`missing=0x0` 与 `core=gmu-node-missing` 同时出现不是矛盾：v1 记录里节点缺失时
`observed_mask` 为空、`missing_mask` 也只记录“被读到但不可用”的事实，节点级缺失由
`core_error` 表达。本期的诊断 mask 正是为消除这种歧义而加。

## 3. 新增只读可观测性

### 3.1 诊断导出

`yudi_gmu31_platform_xnu.cpp` 新增（不改任何既有返回码语义）：

```c
extern "C" int yudi_gmu31_xnu_platform_diag(const YudiGmu31Diag **out_diag);
```

返回值与 `yudi_gmu31_xnu_platform_stage5_status()` 相同（stage5 固定错误码），
内容由 `yudi_gmu31_diag.h` 定义，每 boot 解析一次后稳定：

| 字段 | 含义 | 来源 |
| --- | --- | --- |
| `node_seen` / `node_missing` | `gpu`/`gmu`/`gpu-rscc`/`gmu-pdc`/`gmu-ao` 是否被 ADT 选中 | glue 实际选中的节点指针，非推断 |
| `attr_seen` / `attr_missing` | reg / interrupts / firmware-name / clock / power 是否**全部**可用 | 两级 observed_mask 合成 |
| `error` / `core_error` | stage5 与 v1 校验器的固定错误码 | 既有校验器 |
| `ready_mask` / `ready_required` | 只读 owner 注册表快照；今天恒 0 / 0x3f | `yudi_gmu31_ready_mask()` |
| `prepared` | stage5 校验器推导值；今天恒 0 | `YudiGmu31Stage5Status.prepared` |
| `stage31_wired` | 本期恒 0（stage31_request/stage32_inputs 未实现） | glue 显式传 0 |

一个属性位只有在“所有携带它的节点都读出可用值”时才置位，因此 `attr_missing=0`
严格强于“某些节点有 reg”。

**`struct_version = 0` 表示“不可用”**：glue 拿不到合法记录（NULL、版本或长度不符）时
仍会交回一个全零快照，此时所有 mask 的 0 都不是“观测到没有”，而是“没有观测”。
格式化器对 version=0 直接返回 `ERR_INPUT`，发射器因此不会打印；任何消费方也不得把
全零 mask 当作事实。

### 3.2 一次性 kmsg

平台解析完成处（stage31 入口之前，`resolve_status()` 内）在既有固定行之后**追加一条**：

```
yudi-gmu31: diag prepared=0 error=<stage5 名> core=<v1 名> node_missing=0x........ attr_missing=0x........ ready_mask=0 ready_required=0x0000003f stage31=unwired
```

契约：

- 每 boot 一次（`gStatusResolved` + 发射器自己的 state 字双重保证），禁止刷屏；
- 只读：不改变返回码，不改变 `platform_prepared()`；
- 尽力而为：sink 缺失、缓冲区不足、记录版本不符时**静默不发**，且不再重试，
  不允许把日志失败变成平台判定；
- 不宣称成功：`prepared` 只在 stage5 校验器给出 1 时才可能为 1，本期恒 0。

既有 `yudi-gmu31: platform ...` 行**格式未改**，历史文档与真机日志的判读方式仍然有效。

## 4. 反伪造门

`scripts/yudi-gpu/check-stage31-no-forgery.py` 静态扫描 `scripts/yudi-gpu/*.c/*.cpp/*.h`
（排除 `test_*`、`*_test.h`、`*_stub.*`），先剥注释、再按预处理器剔除 `HOST_TEST`
分支（生产构建从不定义这些宏），然后判五条规则：

| 规则 id | 拒绝的形状 | 为什么 |
| --- | --- | --- |
| `test-symbol` | 生产文件引用 `yudi_*_test_*` 符号 | 测试入口不得进入内核链接 |
| `host-test-seam` | 生产文件 `#define` 一个 `YUDI_*HOST_TEST`；在条件编译外引用；出现未登记的 (file, macro) 组合 | 新后门必须显式登记并解释为何不能伪造 ready |
| `ready-mask-write` | 在 `yudi_gmu31_ready.c` 之外写 `gReadyMask`；非 owner 调用 `yudi_gmu31_ready_report()`；把常量赋给 ready mask（`READY_BASELINE` 之外） | 只有 owner 能上报自己的位，且每文件只允许登记的常量写法一次 |
| `prepared-forgery` | 生产 glue 里把非零字面量赋给 `prepared`（十进制、`0x` 十六进制、带 `u`/`l` 后缀）；`platform_prepared()` 返回字面量 1 | `prepared` 只能由校验过全部事实的校验器给出；`prepared = 0`/`0x0` 这类归零写法不拦 |
| `boot-arg-default` | 生产默认启用 `yudi-gmu31-xnu=1` / `yudi-gmu31-cm3-release=1`（字面 `=1` 或 `PE_parse_boot_argn` 失败仍返回启用） | 阶段门不得被默认打开 |

`SEAM_BASELINE` 记录仓库中已存在、属于其他阶段且由条件编译隔离的 seam；新增一对即变红。
`READY_BASELINE` 只保留 `yudi_gmu31_stage5.c` 中把 v1 记录 ready 位预置为全 1 的那一处
（stage5 随后用 owner 注册表重新判定），同一文件出现第二处即变红。

`test-stage31-no-forgery.py` 用临时拷贝做 mutation 证明：15 个用例，其中 12 个分别给每条
规则注入一次伪造并要求“恰好该规则变红”（含 `prepared = 0x1` 与“失败 boot-arg 仍启用”），
另 3 个要求干净树为绿、`prepared = 0`/`0x0` 归零写法不误报、空目录为用法错误。
门与 mutation 均接入 `run-stage31-wiring-tests.sh` 与 `run-host-tests.sh`。

门是文本级 lint：它能拦住本期可能写出的伪造形状，不能证明“不存在任何伪造”。

### 4.1 生产归档必须闭包（`-force_load`）

`build-yudi-gpu-clock-probe.py` 产出的 `libYudiGpuClockProbe.a` 通过
`FLAG = '-Wl,-force_load,{tree}/build/yudi-gpu-clock-probe/libYudiGpuClockProbe.a'`
（`set_linked()` 写入 `unixnu.toml` 的链接参数）直接力加载进内核，所以归档里的**每个**
object 都会到达最终链接：glue 引用 `yudi_gmu31_diag_build()`/`yudi_gmu31_diag_emit_once()`，
只要 `yudi_gmu31_diag.c` 不在生产源清单里，内核链接就是未定义符号，而不是“多一个没人用的
helper”。

本期因此把新 TU 同时补进三处：生产源清单、`header_sha256`（`yudi_gmu31_diag.h`）与必需符号门
（`_yudi_gmu31_xnu_platform_diag`、`_yudi_gmu31_diag_build`、`_yudi_gmu31_diag_format`、
`_yudi_gmu31_diag_emit_once`）。`run-board-archive-tests.sh` 的导出白名单也同步到四个 diag 导出。

`board.toml` 不需要改：它只声明用哪个脚本打包，`-force_load` 的闭包责任在该脚本的源清单，
而 `phasec_contract_link` 记录的是 contract 链接面，不是归档全部内容。

`test-stage31-diag-link.py` 是这个约束的最小可执行证明：

- 带 `yudi_gmu31_diag.o`：glue + 五个 GMU31 模块 + 假 IOKit 链接目标 → 链接成功并运行；
- 不带它：同一条链接命令必须失败，且报错含 `yudi_gmu31_diag_build` 或
  `yudi_gmu31_diag_emit_once`，否则用例判失败（避免“链接失败于别的原因”被当成证明）。

## 5. 六个 owner 依赖链

`ready_mask` 六位与 `yudi_gmu31_ready.h` 一一对应；每位只能由该 owner 在自己的初始化路径上报，
且一次只报一位。今天的真实状态：

| owner | 当前能力（生产） | 真实证据 | 缺失后端 | 依赖顺序 | 不得伪造的验收条件 |
| --- | --- | --- | --- | --- | --- |
| CLOCK | 无 clk/provider；GPUCC RCG/HUB 只有离线模型 | host 离线用例 + 父源链推导（GPLL0→GCC→GPUCC） | XNU 侧 GPUCC provider、RCG safe-config/ROOT_EN、`0x62000`/`0x62018` 真实读写 | 1（与 POWER 并行前置） | 只有 RCG 读到目标频点、HUB 频率回读一致后才允许 `yudi_gmu31_ready_report(CLOCK)` |
| POWER | 无 regulator 框架；vddcx/vdd 仅 ADT 名称可见 | ADT 名称解析（离线 fake 树） | RPMh/BCM 投票与 rail 使能、电压回读 | 1（与 CLOCK 并行） | 电压/rail 状态有回读证据；不得用 `unixnu,power-domain-names` 存在当成就绪 |
| RPMH | S0 RSC 传输/命令合同（离线 host） | host 合同用例（超时/部分/重入/错误 TCS） | 真机 RSC/TCS 归属与响应 | 2（CLOCK/POWER 投票的通道） | 至少一次真实 RSC 请求/响应与 TCS 归属证据；离线 PASS 不算 |
| ICC | S0 release-source、owner_epoch、census（离线） | host 合同与 retained 负例 | 真机 ICC 拓扑/BCM 提交完成与 owner 世代 | 2（与 RPMH 同层） | 提交完成与 owner epoch 匹配；`owner_epoch` 漂移必须 fail-closed |
| SMMU | 阶段 8 离线多流计划/域/故障 | host 离线用例 | 真机 SMMU 语境编程、fault 处理 | 3（GMU 固件寻址前） | 上下文/流表按真机 FDT 装配且无 fault；不得复用 diting 地址 |
| GMU_PREPARE | stage5 只读解析 + 门控（本期） | 真机 `core=gmu-node-missing`（补丁前）+ fake 树 host 用例 | 固件加载、GMU 窗口编程、HFI 队列准备 | 4（全部前置就绪后） | 固件哈希、窗口、队列与 ACK 布局均有真机证据后才报 GMU_PREPARE |

顺序原则：**任何一位未上报 → `prepared` 保持 0 → stage31 保持 `-3`**。CM3 释放与 HFI
INIT 不在本期，也不因为“门变绿”而自动获得授权：它们是阶段 6/7 的独立证据目标。

## 6. 真机重验需要看到的日志行

重验前提：包含本期诊断的 `vendor_boot_b` 候选 + 同次构建的空 ramdisk `boot.img`，
boot-arg 仍是 `yudi-gmu31-xnu=1`（不新增参数）。成功标准是**判读**，不是“没有 panic”：

| 期望日志 | 判读 |
| --- | --- |
| `yudi-gmu31: platform owner-not-ready core=ok missing=0x3f00 ready=0x0 prepared=0` | ADT 白名单生效：窗口/IRQ/固件全部解析通过，只差 owner（`0x3f00` = 六位 ready 缺失左移 8 位后的 missing_mask） |
| `yudi-gmu31: diag prepared=0 error=owner-not-ready core=ok node_missing=0x00 attr_missing=0x00 ready_mask=0 ready_required=0x0000003f stage31=unwired` | 五个节点、五类属性全部命中，ready 仍为 0 —— 本期期望的最强结果 |
| `stage31 rc=-3 retained=1 stage32=unwired` | 仍然 fail-closed 保留，不重试，符合预期 |

反例判读：

- `node_missing=0x1f` + `core=gmu-node-missing`：白名单/ADT 仍没生效，回到补丁链路排查；
- `node_missing=0x00` 但 `attr_missing` 非 0：节点选到了但某个属性不可用，
  按 bit 定位（`ATTR_REG`/`INTERRUPTS`/`FIRMWARE`/`CLOCK`/`POWER`）；
- `prepared=1` 或 `ready_mask` 非 0：与本期代码不符，属于伪造或未记录的并行改动，
  必须停止并按反伪造门追溯；
- `error=ambiguous-node`：同一 `unixnu,adt-name` 出现多次，必须先去重再谈就绪。

### 6.1 `node_missing=0x1f` 的两种来源

“一个节点都没选中”和“`unixnu,adt-name` 重复”在 mask 上都是 `0x1f`（本期 mask 只表达
“未观测”，不区分原因），必须靠错误码区分：

| 场景 | `diag.error` | `diag.core` | kmsg 片段 | 含义与下一步 |
| --- | --- | --- | --- | --- |
| `adt-name` 重复 | `ambiguous-node`（-3） | `ok`（0） | `error=ambiguous-node core=ok node_missing=0x0000001f` | 树里同名节点多于一个，glue 拒绝二选一；先修 DTS 去重 |
| 完全没有匹配 | `core`（-2） | `gmu-node-missing`（-2） | `error=core core=gmu-node-missing node_missing=0x0000001f` | 五个名字一个都没命中，回到 ADT 白名单补丁与 `unixnu,adt-name` 事实 |
| 记录不可用 | 任意 | 任意 | 不打印（`struct_version=0`） | glue 拿不到合法记录，mask 全零不代表缺失 |

## 7. 验证状态

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 诊断 mask + 一次性日志 | `run-stage31-wiring-tests.sh` | 7 用例 + 7 单元检查，真编译真运行；UBSan 用溢出探针确认强制，ASan **NOT_RUN**（同一探针判定本机 zig 只链接不强制 `-fsanitize=address`） |
| 反伪造门 | `check-stage31-no-forgery.py` | 5 条规则 / 153 个生产文件，干净树为绿 |
| 门的 mutation 证明 | `test-stage31-no-forgery.py` | 15 用例（12 条负例分规则变红 + 干净树 + 归零不误报 + 用法错误） |
| 最小链接用例 | `test-stage31-diag-link.py` | 带 `yudi_gmu31_diag.o` 链接并运行通过；不带它按预期在 `yudi_gmu31_diag_build`/`emit_once` 失败 |
| 既有中断解析/board archive | `run-board-archive-tests.sh` | 11 用例保持 PASS，导出白名单新增 `yudi_gmu31_xnu_platform_diag`，arm64 门新增 `yudi_gmu31_diag.o` |
| 真实内核构建 | `scripts/package.sh --os <profile>` | **NOT_RUN**：本沙箱无 UniXNU 检出、固件缓存与 macOS 交叉工具链，未做 `-force_load` 的真实内核链接 |
| 真机（本期诊断合同，2026-12-19） | — | **NOT_RUN**：本期分支自身未刷机、未读日志 |
| 真机 stage31 重验（2026-12-20，session `73EB5288`） | `python3 scripts/read-yudi-log.py --serial 5329c7f4 --partition unixnu --output logs`（维护者本地执行） | 第 6 节三行各出现一次、`prepared` 仍 0、`rc=-3` 保持 fail-closed；细节与未闭合项见 §7.1 |

host/离线 PASS 不等于真机；`UNKNOWN`、`NOT_RUN`、`0` 与“稳定读取”是不同事实。

上表的用例数与规则/文件数是该轮**当时**的复核计数，不是当前门状态：反伪造门在
2026-12-21 的当前计数是 13 规则 / 178 个生产文件，`test-stage31-no-forgery.py` 43 用例。

### 7.1 2026-12-20 真机重验（session `73EB5288`）

运行输入：设备仓 `main 87252e81` + `8812d814`（stage9 导出正则修复，属构建使能而非硬件改动）、
UniXNU 检出 `3a16c844`（ADT 补丁 0002/0003）、`apply-stage31-wiring.py` 插入的 stage31-only 块、
构建时临时在 `board.toml` 加入 `yudi-gmu31-xnu=1`（构建后已恢复，仓库默认值未变）。
刷机、启动与读日志均由维护者本地执行，本仓库未参与。

`kmsg-early.txt` 492–494 行，各出现一次：

```text
yudi-gmu31: platform owner-not-ready core=ok missing=0x3f00 ready=0x0 prepared=0
yudi-gmu31: diag prepared=0 error=owner-not-ready core=ok node_missing=0x00000000 attr_missing=0x00000000 ready_mask=0 ready_required=0x0000003f stage31=unwired
yudi-gmu31: stage31 rc=-3 retained=1 stage32=unwired
```

判读：五节点与五类属性全部命中；该行能打印即说明记录 `struct_version != 0`，
所以 `node_missing`/`attr_missing` 的 0 是“观测到全部存在”，不是 §3.1 里的“没有观测”。
`ready_mask=0`、`prepared=0`、`rc=-3` 与本期合同一致；无 CM3/HFI、无 `FW_INIT_RESULT` 读取、
无 GPU DDR/SMMU 访问（日志里唯一的 SMMU 字样是 UFS 的 `h:SMMU and request list`），
三 eligibility 与 `release_ready()` 仍为 0。`stage32=unwired` 来自 stage31-only 块；
`patches/xnu-ipados18/yudi-gmu31-stage31-32-wiring.patch`（同时接 stage32）打印的是 `stage32=skip`，本轮未使用。

`prepared` 是否仍 0：**是**。这次跑到的是“ADT 解析全部通过、失败点前移到 owner 未就绪”，
即 §6 期望的最强结果，而不是 stage31 成功。

下一层缺口：六个 owner 一位都没有上报。第 1 层是 CLOCK/POWER（GPUCC RCG/HUB 频点与
regulator 电压的真实回读），之后才是 RPMH/ICC 的 TCS 归属与 `owner_epoch`、SMMU 语境编程，
最后才是 GMU_PREPARE 的固件哈希/窗口/队列。这些回读证据出现前 `prepared` 不会变 1，
stage31 的 `rc=0` 路径也无法验证。

未验证：验证包只含日志、补丁与候选 `SHA256SUMS` 清单，镜像、`.adt` 与构建日志不在包内，
因此报告中的候选镜像哈希与“构建产物 ADT 子节点/属性”断言无法复核；这些值不当作已核实事实。
`porting.toml` GPU 区据此新增一条 device 证据（fail-closed 观测），不提升任何 eligibility。
