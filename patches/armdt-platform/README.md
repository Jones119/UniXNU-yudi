# UniXNU（非本仓库）补丁

本目录的补丁**不应用到 `UniXNU-yudi` 设备仓库**。它们修改的是 UniXNU 主仓库的
文件，必须在 UniXNU 检出（例如 `/home/gaojie/work/UniXNU-Yudi/UniXNU`）里应用：

| 文件 | 目标仓库与路径 | 作用 |
| --- | --- | --- |
| `0001-yudi-psci-halt-restart.patch` | UniXNU | `ArmDTPlatform.cpp` 增加 `haltRestart()`，重启/关机走 `/psci` 声明的 hvc/smc 通道 |
| `0002-devicetree-aapl-phandle.patch` | UniXNU | `scripts/unixnu/devicetree.py` 为 FDT 的 `phandle` / `linux,phandle` 追加同值 `AAPL,phandle` 别名 |

应用方式（在 UniXNU 检出内，`-p1`）：

```sh
git -C <UniXNU> apply /path/to/UniXNU-yudi/patches/armdt-platform/0002-devicetree-aapl-phandle.patch
```

在本仓库内执行 `git apply` 会因路径不存在而失败，这是预期结果；本仓库只保管补丁
原文与说明，不复制 UniXNU 代码。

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

## 仍缺少的白名单（只记录要求，未提供补丁）

同一 `hardware_properties()` 还按白名单选择性导出属性，`unixnu,adt-name`、
`firmware-name`、`unixnu,clock-names`、`unixnu,power-domain-names` 目前不在其中，
stage5 glue 因此读到空节点集合。要求与证据见
`docs/gpu-stage6-stage31-candidate.md`。
