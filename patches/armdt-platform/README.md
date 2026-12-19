# UniXNU（非本仓库）补丁

本目录的补丁**不应用到 `UniXNU-yudi` 设备仓库**。它们修改的是 UniXNU 主仓库的
文件，必须在 UniXNU 检出（例如 `/home/gaojie/work/UniXNU-Yudi/UniXNU`）里应用：

| 文件 | 目标仓库与路径 | 作用 |
| --- | --- | --- |
| `0001-yudi-psci-halt-restart.patch` | UniXNU `ArmDTPlatform.cpp` | 增加 `haltRestart()`，重启/关机走 `/psci` 声明的 hvc/smc 通道 |
| `0002-devicetree-aapl-phandle.patch` | UniXNU `scripts/unixnu/devicetree.py` | 为 FDT 的 `phandle` / `linux,phandle` 追加同值 `AAPL,phandle` 别名 |
| `0003-devicetree-adt-strings.patch` | UniXNU `scripts/unixnu/devicetree.py` | `STRINGS` 白名单加入 `unixnu,adt-name`、`firmware-name`、`unixnu,clock-names`、`unixnu,power-domain-names` |

应用方式（在 UniXNU 检出内，`-p1`）。`0002` 与 `0003` 都改同一个文件，按
**0002 → 0003** 的顺序应用，逐个先 `--check`。`0002` 只对尚未应用它的检出执行；
已应用的检出直接跳到 `0003`（否则 `--check` 会因上下文已被改写而失败）：

```sh
U=<UniXNU>; P=/path/to/UniXNU-yudi/patches/armdt-platform
if git -C "$U" apply --check --reverse "$P/0002-devicetree-aapl-phandle.patch" 2>/dev/null; then
  echo "0002 已应用，跳过"
else
  git -C "$U" apply --check "$P/0002-devicetree-aapl-phandle.patch" &&
    git -C "$U" apply       "$P/0002-devicetree-aapl-phandle.patch"
fi
git -C "$U" apply --check "$P/0003-devicetree-adt-strings.patch" &&
  git -C "$U" apply       "$P/0003-devicetree-adt-strings.patch"
```

在本仓库内执行 `git apply` 会因路径不存在而失败，这是预期结果；本仓库只保管补丁
原文与说明，不复制 UniXNU 代码。

应用后的离线校验（不构建、不接触真机）：

```sh
python3 <UniXNU-yudi>/scripts/test-devicetree-adt-strings.py \
  --devicetree <UniXNU>/scripts/unixnu/devicetree.py    # 期望 rc=0
python3 -m py_compile <UniXNU>/scripts/unixnu/devicetree.py
```

`test-devicetree-adt-strings.py` 在未给 `--devicetree` 或该文件不存在时返回
`77`（NOT_RUN，目标属于 UniXNU 检出）；缺任一名字，或 `phandle`/`linux,phandle` 来源
比较、`AAPL,phandle` 的 `append(...)`、其 `any(...)` 去重守卫缺任一项时返回 `1`。
`scripts/yudi-gpu/run-host-tests.sh` 已接入该用例，`77` 在那里记为 SKIP。

## `0002` 解决什么问题

XNU `iokit/Kernel/IODeviceTreeSupport.cpp` 只把同时具备 `#interrupt-cells` 和
`AAPL,phandle` 的节点登记为中断父节点（`AddPHandle()`），`IODTFindInterruptParent()`
随后用 `FindPHandle()` 查表。若 ADT 里只有 FDT 拼写的 `phandle`，查表返回 `NULL`，
`IODTMapOneInterrupt()` 仍调用 `IODTGetICellCounts(NULL, ...)`，`GetUInt32(NULL, ...)`
对空指针解引用。

2026-12-19 真机上该路径被首次触发：新增的 GPU/GMU ADT 节点是 ADT 中第一批带
`interrupts` + `interrupt-parent = <1>` 的节点，内核在 `InitIOKit` 阶段 data abort：

```text
Kernel data abort, at pc 0xFFFFFFF007965054  (IODTGetICellCounts + 0x2c)
esr: 0x96000005  far: 0x0                    (null dereference)
```

`0002` 让 ADT 生成器保留原属性并追加同值 little-endian `AAPL,phandle`，`FindPHandle()`
因此能命中 `intc`，该 panic 消失。这不代表任何 GPU/GMU 硬件步骤成功。

## `0003` 解决什么问题

`hardware_properties()` 只导出 `STRINGS` 白名单里的属性，白名单缺 4 个名字时它们
在 ADT 里被静默丢弃（不报错）：

- `unixnu,adt-name`：`dts/yudi.dts` 用它标记要导出到 `/arm-io` 的硬件节点（gpu、gmu、
  rsc-apps、cmd-db 等全部依赖它），缺失后 `/arm-io` 下没有这些子节点；
- `firmware-name`：GPU/GMU 固件文件名；
- `unixnu,clock-names`、`unixnu,power-domain-names`：stage5 解析 clock/power 名称用。

后果是 stage5 glue 的节点收集得到空集合，v1 core 直接判 **`gmu-node-missing`**：
2026-12-19 真机日志为 `yudi-gmu31: platform core core=gmu-node-missing missing=0x0
ready=0x0 prepared=0` 与 `stage31 rc=-3 retained=1 stage32=unwired`，stage5 的窗口/IRQ/
名称前置条件一个都没机会校验。因此缺这 4 个属性时 stage5 停在 `gmu-node-missing`，
而不是走到真实窗口/IRQ 校验或 `owner-not-ready`。

这 4 个属性都是合法 NUL 分隔字符串，`STRINGS` 分支已用 `entry.strings(key)` 校验
终止符，不需要新的类型处理；`0003` 只改 `STRINGS` 集合一处（拆成两行）。

边界：`0003` 目前只做到**补丁原文提供 + 离线应用/`py_compile` 校验**。它没有被应用到
任何 UniXNU 检出、没有重建 ADT 或候选镜像、没有真机验证；补齐后的预期是 stage5 的
失败点从 `gmu-node-missing` 前移到 `owner-not-ready`，`prepared` 仍为 0，stage31 仍
`rc=-3`，三个 eligibility 仍为 0。要求与证据见
`docs/gpu-stage6-stage31-candidate.md` §10.1。
