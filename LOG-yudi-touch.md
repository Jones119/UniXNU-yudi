# Yudi 触摸移植日志

每轮完成后追加一节：做了什么、证据、结论、下一步。

## 第 1 轮（2026-12-04 11:45–12:30）

### 做了什么
1. 读交接文档 HANDOFF-yudi-touch.md。
2. C165：下载成功后读回 bootloader CRC（日志 `dl crc`）；`nvtFrameWatch` 轮询 7 个候选地址（日志 `live`）。上机 session `94C8036E`，START 11:56:08，BOOT 11:56:20，kernel `f439ff03`，vendor_boot `586d7695`。
3. C166：`0x120000-0x128000`（32 KB）宽范围逐字节变化检测（日志 `wide`，约 10 s 一次）。上机 session `B7989CC0`，START 12:04:41，BOOT 12:05:00，kernel `39fc87df`，vendor_boot `bf935f20`。
4. 离线对照 stock `nt36532_touch.ko` 的 `nvt_download_firmware_hw_crc` 与我们的 `NvtProtocol.c` 下载序列（只读，未碰设备）。

### 证据
- `dl crc`：ILM golden=result=bin=`f7622b25`；DLM golden=result=`336aafaa`，但 bin=`e10f79bd`。两轮完全一致。
- `live`：7 个候选地址 280-300 次采样，全部零变化。
- `wide`：9 次完整扫描约 90 s，全部 `diff=0`，无读失败。`mcap` 仍全程 `d=0`，报告区仍为 `0xFD`。
- IRQ 低电平占比约 2%，与上一轮一致。
- stock 对照：下载流程一致（bootloader_reset → set_bld_crc_bank 两次 → tx_auto_copy(0x56) → write_firmware → wait_auto_copy → fw_crc_enable → boot_ready → check_fw_reset_state(0xA0)）。
- 与我们的差异只有两处：
  - `fw_crc_enable`：stock 写 `event_buf+0x50 = AE 00`（同时把 `+0x51` 清零），我们只写 `AE`。stock 清 `+0x60` 起 6 字节，我们清 7 字节。
  - `bootloader_reset`：`SPI_RD_FAST_ADDR` 非零时多写一笔 0。设备树里没有 `novatek,spi-rd-fast-addr`（该变量默认为 0），所以这条不构成差异。
- `boot_ready` 里额外的 `boot_rdy=0`、`+0x88=0xA0` 只在 HW-CRC 标志为 0 时执行，我们走 HW-CRC 路径，不适用。
- `nvt_change_mode(0)`：先写 `+0x50=0`，20 ms 后写 `+0x51=0xBB`，与我们的 normal-mode 一致。
- `nvt_clear_fw_status` / `nvt_check_fw_status`（`+0x51` 清零后等 `0xAx`）只出现在 MP、基线、自测路径，stock 下载和 probe 流程不使用。

### 结论
- 镜像已进入芯片并被 ROM 认可，下载序列与 stock 基本等价，不是主要嫌疑。
- 修正上一轮判断：`fw info`（`event_buf+0x78`）能读出校验通过且数值合理的信息（ver=18、abs=28800x18000、pid=597b），这类运行时缓冲区不在镜像里，说明固件至少启动过一次，除非它是上次开机的 SRAM 残留。H1（固件没执行）因此不能当首要结论，需要冷启动对比来区分。
- 报告区冻结更像固件在跑但没有扫描输出，嫌疑转向模拟前端/供电（H2）或缺少启动扫描所需的动作。
- 未解疑点：DLM 的 golden 读回值（`336aafaa`）≠ 我们写入的 `e10f79bd`，原因待查。

### 下一步
1. 冷启动对比（需用户完整断电，无代码改动）：看 `0x125a00`、`0x122930` 是否变成随机或全 0/FF，同时看 `fw info` 是否还能读出。
2. 代码：在 `nvtFrames` 里按 stock 的 `fw_crc_enable` 补写 `+0x51=0`，并给 `nvtFrameWatch` 加 `event_buf+0x50..0x5f` 与 `+0x78` 的时间序列。
3. 排查 DLM golden 被改写的原因，并核对 stock 对 DLM 长度/CRC 的取值方式。
4. 排查触摸 AVDD/VDDI 的供电来源。

## 第 2 轮（2026-12-04 12:20–12:35，接手自 Trae）

### 做了什么
1. 确认第 1 轮未执行的 C167 已在工作树（`fw_crc_enable` 写 `AE 00`、清 6 字节）；`build-yudi-spi.py` 的 `NvtProtocol.c` 固定哈希同步为 `feb999e7…`。
2. C168：`nvtFrameWatch` 增加 `event_buf+0x50..0x9F`（80 B）0.5 s 时间序列，变化时打印前后 80 B，beacon 增加 `evt=`。说明：`+0x50..0x5F` 本就在 109 B 报告读里，新增的高频覆盖实际是 `+0x78` 的 fw info 块。
3. 构建 kernel `00882b87`、boot `6a289a1e`（未变）、vb `85c302a0`；上机 session `64C70D0E`，START 12:26:18，BOOT 12:26:18，读日志 12:30。

### 证据
- `dl crc`（C167 之后）：`flags=04 ilm g=r=bin=f7622b25 dlm g=r=336aafaa bin=e10f79bd`，与 C167 前完全一致 → C167 不改变 CRC 读回。
- `evt`：100 次采样（约 50 s）`changes=0`，包含 `+0x78` fw info 块；`evt s=20/40/60/80/100 changes=0`。
- `live`：7 个候选 100 次采样全零；`wide`：3 次 32 KB 扫描 `diff=0`。
- `mcap`：119 次采样全部 `d=0`、sum 恒为 `2641,1980,2571,2422`。
- **mcap 的 sum 与上一轮不同**（上轮 `2509,1960,2165,2658`）→ 这批数据逐启动变化，不是固定常量表；本轮内 119 次采样不变。
- **两轮一致的转变**：下载后 `evt` dump（event_buf+0）是 `ff 00 00 00 00 00` 重复空槽，normal-mode 后 `evt-after` 仍是它（仅多出 `0xBB`）；但 19 s 后观察器首次读到 109 B 已全为 `0xFD`。`ff…→FD…` 发生在 normal-mode 之后、观察器启动之前，现有代码没有覆盖这个窗口。
- 报告区仍只有 1 次变化（`b0=fd b1=fd`），`report polls=… changes=1`；本轮 IRQ 启动即低，全程约 2% 低电平。

### 结论
- C167 不是根因（CRC 读回与报告行为都没变），但它让下载握手与 stock 一致，保留。
- fw info 在运行时内存（`0x125878`，不在 DLM 镜像内）且下载后即有值 → 固件至少执行过初始化；H1（完全不执行）进一步弱化。
- mcap 数据逐启动变化、启动内冻结 → 更像固件初始化时的一次性基线（带噪声），而不是固定表或纯残留。
- 报告区的 `ff 00… → FD…` 转变说明 normal-mode 之后有状态变化，但转变时刻未被观测。

### 下一步
1. 高采样率抓 `event_buf+0x00..0x6C`：normal-mode 前 5 s、后 20 s，每 100 ms 一次，记录变化时间与字节，定位 `ff→FD` 的写入者与时机。可顺带把 `nvtFrames` 的 300 次 THP peek 缩到 3 次，让观察器在 normal-mode 后约 1 s 就开始读。
2. 冷启动对比（无代码）：完全断电冷启动，看 `0x125a00` 的 sum 是否再次变化、fw info 在下载前是否存在。
3. A/B：加 `yudi-mode=0` 跳过 normal-mode，确认 `FD` 是否仍出现（stock 本来不调用 `nvt_change_mode`）。
4. 继续排查触摸 AVDD/VDDI 供电。

## 参考调研：liuqin（小米平板 6 Pro，SM8475）— 2026-12-04 12:45

来源：
- 设备列表 <https://unixnu.com/zh/devices/>
- liuqin 输入记录 <https://unixnu.com/zh/devices/liuqin-document97>（porting.toml 的 `input` 段）
- 驱动源码 <https://github.com/Document97/UniXNU-liuqin/blob/liuqin/drivers/LiuqinTouch/liuqin_nvt.c>
- 硬件事实 <https://github.com/1696108518/iPadOS-liuqin/blob/main/docs/TOUCH.md>

### 硬件相同点
- NT36532、`spi@990000`（QUP0 SE4）、CS0、gpio16-19、IRQ gpio21、**无 reset 线、无独立供电**（面板给 TDDI die 供电/复位）。
- 固件也是 flashless：上电停在 bootloader，等主机下载；面板 prepare 会复位 TDDI 并丢掉 RAM 固件，所以**每次面板 prepare 后都要重新下载**。
- TOUCH.md 记录 IRQ 为 **edge rising**（与“低有效”相反）；liuqin 驱动实际上不读 IRQ，纯轮询。

### 与本项目现象直接对应的三条
1. `EVENT_FW_STATUS = event_buf + 0x51`。驱动下载后执行 `nvt_clear_fw_status()`：**向 +0x51 写 0 并回读到 0**；之后轮询循环里**每 128 次读就再写一次 0**。源码注释：
   > `nvt_clear_fw_status(): without it the part falls into its recovery loop ~18 s after boot`
   我们在 normal-mode 里向 +0x51 写的是 `0xBB`，之后从不清理 → 恰好约 19 s 后报告区从 `ff 00…` 变成全 `0xFD` 并冻结。**这与我们的实测时间线一致**。
2. 卡死判据：读回的 65 字节里**前 6 字节全为 `0xFD`** = stuck scan loop，驱动会重新下载固件；全 `0x77` = 固件 ESD。0xFD 不是正常空闲。
3. 上电时若 CRC 错误标志被锁存，芯片会进重启循环：trim 地址回 `0xFC`、事件区填 `0xFD`。驱动的 `nvt_stop_crc_reboot()` 处理：向 `0x1FB43E` 写两次 `0xAA`，再向 `0x1FB535` 写 `0xA5` 直到读回 `0xA5`；**每次下载尝试前都调用**。

### 其它可直接借鉴的细节
- 下载后等待 reset state `>= 0xA1`（REK）再继续；我们目前 `0xA0` 就返回。
- 报告读取：直接 `nvt_read(event_buf, 65)` 轮询，10 个 6 字节槽，`status=1` 按下 / `2` 移动；不用 IRQ、不扫页、不读 THP。
- 下载序列与我们基本一致（硬件 CRC、`0x56` auto-copy、`AE 00`、`boot_rdy=1`），差异只有 `nvt_stop_crc_reboot()` 和 `nvt_after_boot()`（等 REK + 清 FW 状态）。

### 其它参考机型（已核对，2026-12-04 13:00）
- **pipa（小米平板 6，SM8250）**：NT36532 + QUPv3_0 SE4（`0x990000` / wrapper `0x9c0000`，9.6 MHz，IRQ GPIO39 rising，CS 11，reset GPIO33），40×60，坐标 0..17999 × 0..28799；固件 `novatek_nt36532_m82_fw_tm.bin` 是 **point-report** 固件；复用 ShengNovatekTouch 的 `NvtProtocol`/`NvtTouchCore`/`GeniSpi`。记录称参考移植触摸在真机可用（该 fork 未验证）。源码要点：
  - `nvt_read_points()` = `nvt_read(event_buf, NVT_POINT_DATA_LEN=108)`，不扫页、不读 THP；
  - `NVT_POINT_CHECKSUM_LEN=65`，校验和位于 `data[0x40]`，覆盖 `data[0..0x3f]`（与我们现有的 `nvtParseReport` 一致）；
  - `NVT_POINT_PRESSURE=98`：压力字节还有一份在 98..107；
  - `nvt_start_reports()` = 等 `0xA1`（REK）50×10 ms + 读 fw info，**不写 0x50/0x51**；
  - `nvt_points_recovery()`：前 6 字节全 `0x77`=ESD、全 `0xFD/0xFE`=watchdog，命中后重新下载固件并重新 `nvt_start_reports()`。
- **sheng（小米平板 6S Pro，SM8550，官方维护）**：NT36532E，走 THP 矩阵帧（我们 vendored 的 `NvtProtocol` 就是它），输入状态 `implemented`；报告格式与 yudi 的 point-report 固件不同，HID/触点跟踪层可参考，协议层不能直接套。
- **diting / mondrian / zizhan（SM8475 手机）**：SoC 相同但触控不是 NT36532，参考价值低；**dagu / elish / enuma / nabu** 为更老平台，同样只作旁证。

### 结论
根因假设（高置信）：我们从未清 `event_buf+0x51`，且 normal-mode 往里写了 `0xBB`，固件约 18 s 后进入 recovery loop，事件区被填 `0xFD`；`mcap` 冻结与 IRQ 异常都是这一状态的后果。
两条外部证据：liuqin（m81）明确要求清 `+0x51` 并周期性重清；pipa（m82）不写 `+0x51`，但对 `0xFD/0xFE` 直接重新下载固件。yudi（m80）需实测确认属于哪一种，因此 C169 同时实现「清状态」与「stuck 重下载」两条兜底。

### 方案 C169（待执行）

改动文件与函数：

1. `scripts/nvt/NvtProtocol.c`
   - 新增 `nvt_stop_crc_reboot(struct nvt_chip *c)`：读 `0x1FB535` 与 trim id；若已在 `0xA5` 且 trim 正常则返回；否则最多 5 次：`0x1FB43E <- 0xAA`（两次，间隔 1 ms）→ `0x1FB535 <- 0xA5` → 回读确认 `0xA5`。在 `nvt_download_firmware()` 的每次 attempt 开头调用（对应 liuqin 驱动 `image_download()`）。
   - 新增 `nvt_clear_fw_status(struct nvt_chip *c)`：最多 20 次，向 `event_buf+0x51` 写 `0x00` 并回读，读到 0 即成功（10 ms 间隔）。返回最后一次状态，供日志和 beacon 使用。
   - 新增 `nvt_wait_running(struct nvt_chip *c)`：轮询 `event_buf+0x60` 的 reset state，等到 `>= 0xA1`（REK）为止（最多 50 × 10 ms）；下载成功后先等它，再读 fw info。
   - `NvtProtocol.h` 导出上述三个函数。

2. `scripts/YudiSpi.cpp`
   - `nvtFrames()`：删除向 `event_buf+0x50` 写 `0x00`、`+0x51` 写 `0xBB` 的 normal-mode 段（旧结论作废）；改为 `nvt_wait_running()` → `nvt_get_fw_info()` → `nvt_clear_fw_status()`，并把结果打进 `yudi-spi: fw status` 日志。
   - THP peek 循环从 300 次降到 3 次（该固件不出 THP），让观察器在下载后约 1 s 内开始轮询。
   - `nvtFrameWatch()`：报告读长度保持 109 字节（pipa 用 108，前 65 字节布局相同）；每约 1 s（每 20 次读）向 `event_buf+0x51` 重写 `0x00`；读回前 6 字节全 `0xFD` 记为 `stuck`、全 `0x77` 记为 `esd`，写进 `report` 日志与 beacon；IRQ 只记录、不再决定是否读。
   - 兜底：连续 10 次 `stuck` 时调用一次 `nvt_download_firmware()` + `nvt_clear_fw_status()`（pipa 的 `nvt_points_recovery` 思路），记录 `recovery=<次数>`；只重试一次，避免刷屏。
   - 保留 `mcap`/`evt`/`live` 诊断，但报告轮询优先级最高。

3. 构建与验证
   - `scripts/dev/build-all.sh all`，确认 kernel 日志 0 错误；刷写需用户同意。
   - 上机判据：启动后 30 s 内出现 `report … b0!=fd` 或 `n=…` 的合法报告；触摸滑动时 `n>=1` 且 x/y 变化；不再出现 `stuck`；`beacon` 的 `evt/mcap` 可选。
   - 若仍 `0xFD`：检查 `nvt_clear_fw_status()` 的回读状态与 `0x1FB535`/trim 值，区分 FW 状态未清 vs CRC 重启循环。

## 第 3 轮（2026-12-04 12:47–13:05，C169 上机）

### 做了什么
1. 实现 C169：`nvt_stop_crc_reboot()`（每次下载前）、`nvt_wait_running()`（等 `0xA1`）、`nvt_clear_fw_status()`（写 0 到 `event_buf+0x51` 并回读）；删除旧的 normal-mode `0xBB` 写入；观察器每 20 次轮询重清状态、识别 `0xFD/0x77`、连续 10 次 stuck 重下载一次；THP peek 300→3。
2. 镜像：kernel `d9afffe3`、boot `6a289a1e`、vb `1634514e`；session `57AC0EFF`，START 12:52:26。

### 证据
- 下载结果首次变成 `reset=a162003220`（`0xA1` REK，之前一直是 `0xA0`）；`dl crc-reboot flag=00->a5 loop=0 tries=1`。
- `fw info run=0 state=a30c003220`、`fw status clear=0 status=00 tries=1` → 状态清除成功。
- `evt-after +64` 显示 `event_buf+0x50/0x51` 已为 0（旧版本这里是 `00 bb`）。
- 报告：`report 1 b0=ff b1=00`（启动空槽）→ poll 48 出现 `stuck fd`，`report 2 b0=fd b1=fd`；自动重下载一次后 `ff 00`，约 3 秒后再次 `fd fd`。
- `mcap s=2..5` 出现真实变化（`d=255/255/166/252`，sum 变化），`s=6` 起 `d=0` 并冻结；beacon `mcap=255 evt=0 rec=1 st=00`。
- 本轮 mcap sum 又与上轮不同（`2366,2204,2514,2704`），说明每次启动的基线都不同。

### 结论
- C169 明显改善：固件首次进入 REK、状态清除成功、下载后确实做了一次扫描（mcap 有变化），不再是“从未启动”。
- 但固件在约 3 秒后进入 `0xFD` 状态并停止更新扫描数据；触摸期间无任何合法报告。
- 当前首要怀疑：观察器的额外页读取（mcap/live/evt/wide，尤其 32 KB wide sweep 与跨页读）可能触发固件看门狗/总线异常；其次是固件仍缺少某个主机侧动作。

### 下一步（C170，已构建未刷）
- 加 `yudi-diag` 开关（默认 1），本轮启动参数写死 `yudi-diag=0`：只轮询 65 字节 point report（与 liuqin/pipa 相同），不读 mcap/live/evt/wide；报告长度从 109 降到 65，前 3 次变化打印 16 进制。
- 镜像：vb `44cf370e`、boot `6a289a1e`。
- 判据：若 `0xFD` 不再出现、触摸能出点 → 诊断读是干扰源；若仍 `0xFD` → 固件/模拟前端问题，转供电与固件握手排查。

## 第 4 轮（2026-12-04 13:15–13:30，C170 + 内存映射修正）

### 做了什么
1. 刷 C170 隔离镜像（`yudi-diag=0`，只轮询 65 字节报告）。
2. 离线取主线 nt36xxx 内存映射（`nt36xxx_mem_map.h`，cascade 映射）。

### 证据
- C170（session `FACC79C6`）：`report watch begin diag=0`，全程无 mcap/live/wide；报告仍是 `ff 00` → poll 32 变 `fd fd`，重下载一次后 poll 60 再变 `fd fd`。**排除“诊断读干扰固件”**（H-A 不成立）。
- 本轮 `reset=a000003220`（C169 是 `a1`），但 `nvt_wait_running` 随后读到 `state=a3`，说明 REK 达成；`fw status clear=0 status=00`。
- 主线 `nt36xxx_mem_map.h` 的 NT36532-cascade 映射：
  - `EVENT_BUF_ADDR = 0x125800`（与现有一致）
  - `RAW_PIPE0/1 = 0x10B200`、`BASELINE = 0x109E00`
  - **`DIFF_PIPE0 = 0x128140`、`DIFF_PIPE1 = 0x129540`**（真正的互容差值缓冲区，每个 4800 B）
  - FW history 为 `0x121AFC/0x121B3C`（single 映射才是 `0x122930/0x122970`）
- 此前 C164 采样的 `0x125a00/0x125c00/0x125e00/0x126a00` **不是互容数据**；C166 宽扫 `0x120000–0x128000` 恰好停在 `DIFF_PIPE0` 前 0x140 字节，从未覆盖真正的差值区。

### 结论
- `0xFD` 与我们的诊断读无关，是固件启动约 2 s 后自身进入的状态。
- 之前“mcap 冻结”的结论建立在错误地址上，不能用来判断模拟前端；需要用 `0x128140/0x129540` 重新测。

### 下一步（C171，已构建未刷）
- mcap 窗口改为 `0x128140 / 0x128A40 / 0x129340 / 0x129540`；
- wide 扫描改为 `0x128000–0x12B000`（完整覆盖两个 DIFF_PIPE）；
- fw history 同时读 cascade 与 single 两对地址；
- 恢复 `yudi-diag` 默认开（board.toml 已删除 `yudi-diag=0`）；
- 镜像：kernel `303a3dfa`、boot `6a289a1e`、vb `79accded`。
- 判据：静止时 DIFF_PIPE 若有噪声、触摸时变化明显 → 扫描与模拟前端正常，问题在报告生成；若始终零变化 → 固件没有在扫描，继续查固件状态。

## 第 5 轮（2026-12-04 13:43–13:59，C171 + C172）

### C171（session `7A413955`，vb `143b5f83`）
- mcap 覆盖两套映射的 DIFF_PIPE 后，启动前几秒确实有真实变化：`0x128140` 的 sum `0→5630→10189→6653→0`，`0x129540` 也有变化；约 10 s 后冻结为 `0,4621,8728,11071`。
- 宽扫在两区间（`0x128000` / `0x11B000`）之后全部 `diff=0`。
- 报告仍是 `ff 00` → poll 48 `fd fd` → 重下载 → poll 86 再 `fd fd`。
- cascade history 地址 `0x121AFC/0x121B3C` 是随机字节（可能是未初始化 SRAM），single 地址 `0x122930/0x122970` 仍是 0x03xx 结构化数据，不能作为崩溃日志。

### C172（session `EF42DD5B`，vb `f492c35d`）
- 增加 `nvt_start_scanning()`（cmd 0x19 + doze delay + cmd 0x01 mode 2）与 RAW/BASELINE 采样。
- `start-scan rc=-110`：即使在 REK 状态，固件**不消费** `{0xBF,cmd,...}` host command（再次确认）。
- mcap 窗口改为 `0x10B200 (RAW) / 0x109E00 (BASELINE) / 0x128140 (DIFF) / 0x11BFC4 (single DIFF)`：只有 DIFF 在启动后变化一次（s=2 的 sum 3321 → s=3 归 0），RAW/BASELINE 在 130+ 次采样（约 70 s）内**完全不变**。
- 宽扫 `0x109000` / `0x128000` 两区间 4 次全部 `diff=0`。
- 报告：`ff 00` → poll 12 `fd fd` → 重下载 → poll 48 再 `fd fd`；`evt=1`（host command 写入的 0xBF 残留）。

### 结论
- 固件启动后会做一次短暂的扫描/写差值，约 3–4 s 后停止；RAW/BASELINE/DIFF 全部冻结，报告区全 `0xFD`。
- host command 路径不可用（-110），排除 `nvt_start_scanning` 作为启动扫描的缺失动作。
- 现在没有任何主机侧写操作能解释这 3–4 s 的停止；更像固件在等某个硬件响应（AFE/TDDI）或自身看门狗。
- 下一步应转为离线：对比 stock 面板初始化/TDDI 复位时序，确认触摸 AFE 的供电与时钟依赖；可选一次上机验证“延迟 touch 探针到显示稳定后”是否改变 3–4 s 的停止时间。

## 第 6 轮（2026-12-04 14:03–14:23，stock 面板对比 + C173）

### 离线对比（stock）
- 面板节点：`mi,is-tddi-flag`，`qcom,platform-reset-gpio = <&tlmm 0>`，`qcom,mdss-dsi-reset-sequence = <1 1 0 3 1 15>`，ESD IRQ gpio20；面板电源 vddd/dvdd/vsp/vsn 由 GPIO regulator 控制。
- `vendor_dlkm` 里的 `msm_drm.ko` 负责解析 `mi,is-tddi-flag`（日志 “panel is tddi”），并导出 `mi_of_drm_find_panel_for_touch`。
- stock 触摸驱动 `nt36532_touch.ko` 通过 `of_drm_find_panel` 拿面板，注册 `panel_event_notifier`，**固件下载跟在面板 on 事件之后**；触摸生命周期与面板绑定。
- 我们的显示是 GOP/legacy 路径：不跑 DSI 初始化、不碰 gpio0，面板由 ABL 初始化，触摸下载发生在很久之后。

### C173（session `4117A9D1`，vb `032dd3a4`，kernel `b0639584`）
- 在下载前用 gpio0 重放 stock 复位序列（高 1ms → 低 3ms → 高 15ms）。
- 结果：`dl lib rc=0 reset=a001003220`，但 **`fw info run=-110`**——固件停在 `0xA0`（INIT），没有进入 `0xA1`（REK）。
- 报告区只有最初的 `ff 00`，**不再出现 `0xFD` 转变，也没有任何扫描**；`mcap peak=0`（连启动时的短暂变化都没有）。
- 屏幕按预期变黑（未重新初始化 DSI）。
- 日志里的 `yudi-touch: gesture …` 是旧的 Phase 1 合成触摸，不是真实触摸。

### 结论
- “面板复位后立刻下载”这个顺序**单独做没有效果，反而更差**：TDDI 复位后缺少后续的 DSI 初始化，固件连 INIT 都过不去。
- 这反过来说明：ABL 留下的面板状态本来能让固件到 REK 并短暂扫描；3–4 秒后停止更可能与面板的持续时序（TE/扫描同步）或 AFE 状态有关，而不是“缺少复位”。
- 触摸很可能被**显示/DSI 路径**卡住：要么补一个真正的 DSI 面板初始化（工作量大），要么先确认 ABL 的初始化和 stock 的 on-command 是否一致。
- `yudi-prst` 参数已从 board.toml 移除（代码保留、默认关闭），避免误用。

### 建议
- 暂停触摸上机，先评估“在 XNU 里发 DSI 面板初始化”的可行性；或把当前结论写进交接文档，等显示路径具备面板重新初始化能力后再继续。

## 第 7 轮（2026-12-04 14:40–15:00，按官方顺序补齐 point-report 生产与 HID）

### 做了什么（只改代码，尚未上机）
1. `NvtProtocol.c/.h` 增加 pipa 同款 point-report API：`nvt_read_points(108)`、`nvt_points_checksum_ok`（`data[0x40]` 校验 `0..0x3f`）、`nvt_points_recovery`（6×`0x77`/`0xFD/0xFE`）、`nvt_parse_points`（10 槽，id/state/x/y/pressure）。
2. `YudiSpi.cpp`：观察器改用 `nvt_read_points`；只有校验通过且非 recovery 的完整帧才发布，坏帧整帧丢弃，空帧发布 count=0。新增 `native_touch_seq/count/xs/ys/ids` 与 `yudi_touch_snapshot()`（seqlock + dmb，撕裂读重试，坐标保持 0.1 px）。
3. `YudiTouch.cpp`：报告描述符升级为十指 Touch Screen（Tip/Touch Valid/Contact ID/X/Y + Contact Count，与 pipa 同布局）；新增真实帧线程，100 Hz 读快照，坐标映射 28800×18000→0..32767，按 ID 补发 tip-up；`DigitizerCollectionDispatch` 在 `IOHIDDevice::start` 前设置。
4. `board.toml` 改为 `yudi-touch-hid=1`，移除只对合成手势有用的 `yudi-touch-home=1`；未再启用 `yudi-prst`。
5. `build-yudi-spi.py` 同步协议文件 sha256；构建 0 错误。镜像 kernel `2bf563e2`、boot `6a289a1e`、vb `dc522033`。

### 状态与边界
- 这是**链路代码就绪**，不是触摸已验证：当前固件仍未产生合法报告，所以真实 HID 线程预计只会空转。
- 尚未上机；下一次刷写需用户同意。上机判据：`yudi-spi: report … crc=1 rec=0 n>=1` 且 `yudi-touch: real frame=… reports=… fails=0`；若只有 `crc=0`，继续查传感器/固件而不是 HID。

## 只读调查：TDDI 是否依赖 DSI/TE（2026-12-04 15:05）

结论：**“持续扫描依赖 DSI/TE”证据不足；“面板只供电/复位、SPI 可独立扫描”也未证实。**

- m80 面板是 video mode，未启用 TE；`mi,is-tddi-flag` 在 `msm_drm.ko` 中存入 panel+0x8f0，供 `dsi_panel_pre_prepare`(0x14c364)、post_unprepare、cmd_transfer 分支使用；m80 专用复位分支在 0x14c428，未见每帧控制。
- `nt36532_touch.ko` 的 `nvt_drm_panel_notifier_callback`(0x81bc) 本身没有 SPI/下载/复位，只 suspend 或经 0x848c 排队 resume；`nvt_ts_resume` 在 0xc6b0 下载、0xc6bc 等 A1；probe 另有 3.5 s 下载任务(0x5754)，无 TE/vsync 导入。
- 主线 liuqin 同样是 video/no-TE，panel enabled 后下载，vblank 仅 resume 等一次。
- 推断：C173 更像复位后供电/DSI 状态异常，而非“缺 TE 导致停扫”。
- 未实测：冻结时 rails、gpio0、TE；固件内部是否需要显示时钟未知。
- 下一步建议：**不复位**，先监测冻结前后 gpio0、面板 rails、TE(GPIO86)；均稳定后再单变量补 DSI on-command。

## 第 8 轮（2026-12-04 15:20–15:26，C174 上机，session E47D05AB）

镜像 kernel `b9354476`、vb `f3b5087d`；`yudi-touch-hid=1`。

### 证据
- 下载/状态：`reset=a0…`，随后 `fw info run=0 state=a3…`，`fw status clear=0`。
- 报告：`report 1/2 b0=ff b1=00 crc=0 rec=0 seq=0` → poll 28 `stuck fd`，`report 3 rec=2`（6×FD）；重下载后再次 `ff00 → fd`。**全程没有 `crc=1 rec=0 n>=1`，`native_touch_seq` 始终 0。**
- HID：`yudi-touch: family=0 driver=-1`（与旧版相同，DriverKit 路径），`attach=1 start=1 started=1`，`pair at +2 ms (0x0d/4)`；`started reports=0 real-hid=1`，没有 `real frame`。说明设备发布成功，但没有真实帧可发。
- 面板只读电平（观察器启动时，约下载后 1 s）：
  - gpio0 `ctl=000002c3 io=00000003`：func0、output、high（面板未处于复位）；
  - gpio20 `ctl=00000001 io=00000000`：func0、input、**low**（ESD IRQ 可能处于断言；DT 为 0x2004，需确认上拉/极性）；
  - gpio86 `ctl=00000004 io=00000001`：**func1（不是 GPIO）**，读 IO 位无意义，TE 不能用 gpio 电平判断。
- `live` 中 `0x122930/0x1229b0` 各有 3 次变化（旧 single history 区），其余候选不变；`evt changes=2`。

### 结论
- 新的 point-report/HID 代码没有引入启动问题，但因为无合法帧，仍无法验证 HID 多点/抬起。
- gpio0 稳定为高，不支持“面板一直被复位”；gpio20 为低值得下一步核对（ESD 中断是否常态断言、是否需要清中断）。
- 没有证据支持“缺 TE 电平”：gpio86 是外设功能，不是 GPIO。

### 下一步候选
1. 离线确认 gpio20 的 pinctrl/ESD 语义（stock `mi,esd-err-irq-gpio = <&tlmm 20 0x2004>`，0x2004 的 pull/trigger 编码），以及 msm_drm 是否在 ESD 中断里做恢复/面板复位；若 ESD 一直低，可能解释触摸固件停止。
2. 若 gpio20 正常，则回到固件侧：对比 stock probe 的 3.5 s 下载任务与我们的下载时序，确认是否还有 probe 专属的 SPI 配置/命令。
3. 在拿到 `crc=1` 帧之前，不再改 HID/触点逻辑。

## A/B 槽 vendor_boot 共存验证（C175，2026-12-04 16:52–17:09）

- `yudi-debug.sh` 增加 `SLOT=a|b`（默认 a）、`set-slot a|b`、`slot`；`VB_PART=vendor_boot_$SLOT`，`read-log` 只操作指定槽，避免误刷另一槽。
- 实测：`vendor_boot_a` 刷 stock `fce671b5…`；`vendor_boot_b` 刷我们的 `f3b5087d…`；`set_active b` + `fastboot boot boot.img`。
- 新 session `6D861859`（sequence 608，上一轮 379）证明 B 槽 vendor_boot 被加载：日志含当前镜像的 `real-hid=1`、`panel gpio0` 等行。
- `read-log` 在 B 槽临时刷 stock vb → recovery 读日志 → 刷回我们的 vb，全程未碰 A 槽。
- 结束后已 `set_active a`。**boot_b 仍是 Android boot，`fastboot boot boot.img` 仍需每次下发；槽位只实现 vendor_boot 共存，不是完整双系统引导。**
- 后续：Android = A 槽正常重启；UniXNU = `SLOT=b` 刷/读，`fastboot boot` 我们的 boot 镜像。

## Android stock 恢复与完整 probe 日志（2026-12-04 17:30–18:05）

- 切回 A 槽后仍进 recovery；仅恢复 stock `boot_a/dtbo_a` 无效。经用户同意清数据后，刷 stock `vbmeta_a/vbmeta_system_a`、`metadata`、`userdata`（空 sparse）、`misc`，Android 正常启动，`sys.boot_completed=1`。
- 结论：此前 recovery 的直接原因包含 userdata/metadata 状态不兼容；不是 boot/dtbo 单独损坏。Android 数据已清空。
- stock 日志：`logs/android-stock-20261204-175801/bugreport.zip`，解出的 `bugreport.txt` 内含完整 kernel log；`dmesg.txt` 因 production adb 无 root 只有权限错误，不能当作无内核日志。
- 关键事实：
  - 固件 `novatek_nt36532_m80_fw_csot.bin`，`fw_need_write_size=245760 (0x3c000)`，`cascade_2nd_header_info=1`，`ilm_dlm_num=2`，`info_sec_num=14`，`partition=16`。
  - `nvt_bootloader_reset` → `nvt_tx_auto_copy_mode 2` → `Update firmware success! <190939 us>`；随后 `nvt_get_fw_info: fw_ver=0x18, fw_type=0x01, PID=0x597B`。
  - stock 下载全程约 191 ms（GENI SPI），我们位翻转明显更慢；这是总线时序差异证据，但尚不能证明它导致 `0xFD`。
  - `update_pen_status` 中 `nvt_set_pen_switch` 失败：`send cmd failed, buf[1]=0x7B`，但触屏仍正常；说明个别 host command 失败不等于触摸主链路失败。
  - 触摸 IRQ：`msmgpio 21 Edge NVT-ts`，线程 `irq/370-NVT-ts`；输入设备 `event13 NVTCapacitiveTouchScreen`，10 slots，ABS_MT_POSITION_X/Y 0..28799/17999；另有 PenM80p/P81c 设备。
  - 后续 `ic state is 4`，panel unblank 时 `Touch is already resume`；没有看到额外 start-scan/change-mode 命令。
- 下一步：逐项对比 stock 与我们的 fw_info（尤其 PID/fw_ver/fw_type）、下载耗时和首次报告时序；评估 GENI 修复优先级，不再猜测“缺少启动扫描命令”。

## 第 9 轮（2026-12-05，C177：主机解析器回归 + ESD 反证 + 构建，未上机）

### 代码与测试
- 以 stock Hex-Rays 为准复核报告循环：`/tmp/nvt_pseudo.c` 0x48e9c 内 `v15=(v14>>3)-1`、接受 event 1/2、坐标来自槽内后续 4 字节，压力来自 `buf[v12+6]`，ID 最大 9。
- 修正 `NvtProtocol.c::nvt_parse_points()`：原始 wire ID 1..10 转为触点 ID 0..9；压力改为 `s[5] ? s[5] : 1`。未改 `YudiSpi.cpp::nvtParseReport()`，未放宽 CRC、坐标范围或 recovery 门控。
- 新增 `scripts/test-nvt-points.py`，直接编译生产 `NvtProtocol.c` 并用 ctypes 构造 108 字节协议层帧（109 字节 stock buffer 去掉 dummy）。修复前实测 ID 1/10、压力 255；修复后 7 项协议测试通过，覆盖 ID0/9、非法 ID/event、零压力、校验和、FD/FE/77。
- `NvtProtocol.c/.h` 新 SHA-256 已同步到 `build-yudi-spi.py`：C `6977754228df878ef6c708111495f808c7cc25607dd82ac9023e231a37434191`，H `4d6f44f47dbafaf69f464b855296af2516738a6a6db8eb041f34d1f54451dcca`。
- C176 的 SMMU 审计改为 `yudi-smmu=1` 显式启用，默认不执行；新增源码门禁测试。P1 不带该参数，避免把未验证的 SMMU 读取混入触摸对照。
- 完整构建首次暴露 UFS 补丁幂等问题：0001 已完整应用但后续补丁改变相邻上下文，导致反向完整检查失败、正向重复应用失败。`build-yudi-ufs.py` 增加 `-C0` 反向校验（仍要求所有 hunk 的增删行精确存在），并用临时 Git 仓库回归测试验证；未跳过任何未应用补丁。

### GPIO20 / ESD 结论更新
- 当前生效的 m80 面板节点为 `mi,esd-err-irq-gpio = <&tlmm 20 0x2004>`；运行时 phandle 解析确认第一项是 GPIO20，`0x2004` 为高电平触发。C174 读到的 `gpio20 io=0` 是空闲低电平，不是 ESD 断言。
- Android `interrupts.txt`/`interrupts-after.txt` 中 `esd_err_irq`（msmgpio20 Level）计数均为 0；dmesg 没有 ESD recovery。此前“GPIO20 可能持续断言并导致 FD”的怀疑排除，不再把它列为 P2 首要方向。
- `msm_drm.ko` 的 `mi_esd_err_irq_handle` 只在真正中断/触发后进入等待与 recovery 工作路径；没有证据表明它在 GPIO20 低电平时周期性复位 TDDI。

### 构建结果（尚未刷写）
- `board.toml` 恢复 C174 五项：`yudi-spi=10 yudi-spi-mux=1 yudi-nvt-lib=1 yudi-touch=1 yudi-touch-hid=1`；保留 `native-ufs-root-partition=unixnu`、`data-persist=2`、`noidle=1`、`backlight=0`。启动参数 979 字节；无 `data-reset=1`、`yudi-prst=1`、`yudi-nvt-probe=2`、`yudi-smmu=1`。
- `scripts/dev/build-all.sh all` 成功，kernel log errors=0。
- kernel `ce27fc8491c9753a75cf0547e6e0475b4d8dce8d9640bb78daf6afb8db8ae9e6`；payload `08dfa0329766664b58d2f74b428d227f47457d73734e1be111a5c0e485558b69`；boot `6a289a1e09bd302410e07fba016f41bba7d2ffcbd15ff7f098067cd5e1a4c8e7`；vendor_boot `41317cded21ffa9baa15f5bba8a9001f3eb7515af1ba5108f052a185241f17fe`。
- 构建报告的 `NvtProtocol.c` 源哈希与上述一致，内置固件仍为 `3a1e2942…`。
- **本轮没有 fastboot/adb、没有刷写、没有清数据。** 新 vendor_boot 只在 out 中；B 槽最后实际写入并读回的仍是 C175/C176 时期的 `ae44f80b…`。

### 下一轮（需用户明确同意刷写）
- 先确认 `fastboot devices`、serial `5329c7f4`、`current-slot`；只写 `vendor_boot_b=41317cde…`，`set_active b`，再 `fastboot boot` 上述 boot。
- 尽早读持久日志并核对新 session；首要判据是 `crc=1 rec=0 n>=1`、`native_touch_seq` 增长和 `real frame`。若仍只有 FD/CRC0，不能归因于 HID 或解析器，应继续查固件状态/报告读取对齐/传输时序。

## 第 10 轮（2026-12-05 13:28–13:52，C177 上机 session CED6A9D2）

### 操作与基线
- START 13:27:40；镜像哈希核对无误。13:28:54 确认 current-slot=a，13:28:56 仅刷 `vendor_boot_b=41317cde…`，未碰 A/userdata/metadata/unixnu。
- 按约束由用户完整断电冷启动并重新进入 fastboot；13:31:51 `set_active b` 后 `fastboot boot boot.img=6a289a1e…`。
- 用户确认进入锁屏；手动复位到 fastboot 后，13:39:43 `set_active a`，13:39:46 启动临时 recovery。adb 初次 no permissions，重启 adb server 后恢复。
- 读到新 session `CED6A9D2-612D-4020-A2D4-8798AB15AEAD`（sequence 497），不是旧记录。root manifest、Data mount error=0、Data marker seq=3 均正常；无 panic。

### 触摸证据
- 启动参数确认为 C177：`yudi-spi=10 yudi-spi-mux=1 yudi-nvt-lib=1 yudi-touch=1 yudi-touch-hid=1`，无 `yudi-smmu=1`、data-reset、prst。
- `dl lib rc=0 reset=a161003220`，`dl crc-reboot flag=00->a5 loop=0`；DLM golden/result 仍为 `336aafaa`、host bin `e10f79bd`。
- `fw info ... state=a30c... ver=18 type=01 grid=60x40 abs=28800x18000 pid=597b`，`fw status clear=0 status=00`，`start-scan rc=-110`。
- `report watch begin seconds=900 diag=1`；初次报告 `ff0000...`，约 poll 31 出现 FD，`report 4 rec=2`；连续 10 次后重下载，第二次仍在约 3 s 后 FD。
- 直到 597 s，`crc=0 n=0 seq=0`，没有 `real frame`；HID 仅 `started reports=0 real-hid=1`、`pair at +2 ms`。**解析器修复没有被真实合法帧执行到，不能声称真机多点已验证。**
- `gpio0 io=3` 高，`gpio20 io=0`（高有效 ESD 的空闲低），`gpio86 func1`。
- UFS qd1/8/32 随机读约 52/332/354 MB/s、fail=0；持久化与 Data 正常。

### 报告读取对齐复核
- 反汇编 stock `CTP_SPI_READ`（0x790）：`len=109` 时 SPI transfer 长度 `len+1=110`；成功后 `memcpy(buf+1, rx+2, len-1=108)`。
- 我们的 `nvt_read()` 同样发送 `len+2` 并拷贝 `rx[2..]`；`nvt_read_points(108)` 与 stock 进入调用者 `buf[1..108]` 的 108 字节一致。**报告长度和 rx 下标偏移不是本轮 FD 的解释。**

### 新的单变量：周期清 +0x51
- stock 全模块直接调用重定位枚举显示，`nvt_clear_fw_status` 的调用者只有 `nvt_baseline_open`、`nvt_raw_open`、`nvt_diff_open`、`nvt_pen_diff_open`、`nvt_selftest_open`、`nvt_read_fw_short`、`nvt_read_fw_open`；正常 probe、resume、`nvt_ts_work_func` 均不调用。
- stock point-report work function 只做读取、FD/77 recovery 判断、校验和与输入上报，没有周期清 `event_buf+0x51`。
- C177 仍沿用 liuqin 的每 20 次轮询写 0；首次发生在 poll 19（约 293.6 s），随后 294.0 s 报告开始局部 FD。时间相关不等于因果，但这是尚未在 yudi 上关闭过的单一参考驱动差异。

### C178（已构建并上机，阴性）
- `YudiSpi.cpp` 增加 `yudi-fw-status`，默认 0：关闭每 20 次轮询的 `+0x51=0`；设为 1 可恢复 C177 行为。
- 下载后的首次 `nvt_clear_fw_status()`、start-scan 诊断、FD/77 识别和一次重下载保持不变，避免同时改变多个变量。
- `report watch begin` 增加 `fwstatus=0/1`，用于确认启动参数实际生效。
- 新增第 9 项主机门禁测试；原有 8 项和双系统/UFS 5 项测试通过。
- C178 kernel `3c2d4fb178675e65b17501a0dc5043c6bb6b34a42657512e97b47ab7098491af`；payload `fb162b39580930730c58b2a6d7d040e82ff62fa303b7b90de93373d28ede8d21`；vendor_boot `6b49e3dc5574ab7d38b9c7eff88f5c1504967ef9c370d9b5d255a21c4768c67d`。
- 14:08:18 仅写 B 槽；用户冷启动后 14:09:48 `set_active b` + `fastboot boot`。用户确认进入锁屏并尝试触摸，随后手动复位 fastboot。
- session `25285180-8359-4A00-BF87-C543D59C354D`：`fwstatus=0` 确认生效；`dl lib rc=0 reset=a0…`、fw info 正常、首次 status clear=0、start-scan=-110。
- 首次 `report 1` 后约 poll 49 出现 FD，`report 2 rec=2`；重下载后 poll 94 再次 FD。直到 287 s 仍 `frames=0`、`rec=1`、`seq=0`、无 real frame。Data marker seq=4，root/Data 正常。
- **结论：周期清 +0x51 不是 FD 的原因；C178 阴性。** 不要再把开关这个写操作当作候选修复。

### C178 后新增的静态排除/事实
- stock `CTP_SPI_READ`：109 字节调用对应 110 字节 SPI 传输，成功后 `memcpy(buf+1, rx+2, 108)`；与 `nvt_read_points(108)` 的协议层下标一致。
- stock `request_threaded_irq(hard=NULL, threaded=nvt_ts_work_func)`，没有额外 hard IRQ 清状态；work 读报告前不重新选页，但普通 `nvt_read_reg` 每次选页。liuqin 参考实现也每次 `nvt_read` 选页，因此“每次读前选页”不是我们独有的差异。
- stock `nvt_clear_fw_status` 的直接调用者仅 raw/diff/baseline/pen-diff/selftest/fw-read 调试接口；正常 probe/resume/work 不调用。C178 已验证关闭周期调用仍无效。
- stock `nvt_change_mode` 也只被 raw/fw-read/selftest 调用；正常 `nvt_update_firmware` 成功尾部只有 `nvt_get_fw_info`，不应恢复 `0xBB`。
- C177/C178 的 `dl crc rd` 均为 ILM `g=r=bin=f7622b25`、DLM `g=r=336aafaa`，只有主机 DLM bin=`e10f79bd`；ROM result==golden，不能据此声称 DLM 写入损坏。
- GENI `init rc=-95` 的精确条件是 `info.fifo_disabled && !allow_fifo_disabled && !use_dma`，其中 `if_disable=1`；不是协议识别失败。当前 yudi 未配置 `use_dma`，也未设置 `allow_fifo_disabled`。
- stock 运行时：QUP0 SID `0x5a3`、fastmap/coherent、IOVA `0x40000000–0x4fffffff`，IOMMU group `unmanaged`；GPI0 SID `0x5b6`、group `DMA`。SE DMA 与 GPI DMA 不是同一条路径，不能把物理地址直接写入 SE/GPI 指针。
- `/tmp/vdlkm` 没有独立 `msm-geni-se.ko`，`spi-msm-geni.ko` 的 modules.dep 也未列出它；不要继续按旧记录假设可直接反汇编该模块。
- recovery 下 `/dev/mem` 不存在，`devmem` 无法读 SMMU；QUP/GPI sysfs group 可读。

### 下一步候选（未实施，需先取证）
1. 优先完成一次**只读/小传输的 GENI 单变量验证**前的证据准备：取得 C176 风格 SMMU 审计的有效新 session，或在 stock/root recovery 中找到可用的 IOMMU 寄存器读取途径；明确 `0x5a3` 当前 bank 是否 bypass、是否已有可用 DMA 映射。
2. 若接 SE DMA：参考 sheng `prepareDma()` 的机制（物理连续内存、缓存维护、SMMU bypass/映射），但必须按 yudi 的 `0x5a3`、地址宽度和实际 bank 重新核验，禁止直接复制 SID/物理地址或把 PA 当 IOVA。
3. 若走 GPI：需要单独的 GPI channel 0/1 配置、event ring/descriptor 和 `0x5b6` 映射，不能把现有 SE DMA 寄存器当作 GPI 驱动。
4. 在总线未证明可靠前，不再改 HID、不加 `0xBF` 命令、不重放 GPIO0、不恢复 `0xBB`、不重复周期清状态实验。

## 第 11 轮（2026-12-05 17:09–17:25，C179：QUP/GPI SMMU 审计）

### stock recovery 只读取证
- 挂载 debugfs 成功；有 `gpi_dma/900000` 通道目录和 `qcom_iommu_debug`，但没有可直接读取 apps SMMU 寄存器的节点。
- 临时创建 `/dev/mem` 后 `devmem` 返回 `No such device or address`（ENXIO），确认 stock recovery 未开放 `/dev/mem`；节点已删除，没有写物理地址。

### C179 操作与新 session
- 审计增强为只读输出 S2CR TYPE、CBAR TYPE/VMID、CBA2R、SCTLR、TTBR0、TCR、FSR/FAR 和 global GFSR/GFAR；每次寄存器读取走 `readKeep()` + 持久 flush。
- 17:09:29 仅写 `vendor_boot_b=b0a109bc…`；冷启动后 17:13:00 set_active b + `fastboot boot`。
- 17:17:59 set_active a 并启动 recovery；session `E381320F-E609-4101-B518-0766B6C136EB`，sequence 84。主记录 reason=early/write incomplete，但 ring 中完整保留 85–290 s 的审计和后续日志；Data seq=5，UFS qd1/8/32 fail=0。
- kernel `547da6fbcb627a457f51c65f4c387cb78f5d8cb0773f2c2640c6d89dc9d47f9d`，vendor_boot `b0a109bcc78a494d20bd6fae157300f97b44b1d9053e2a384a47daf17822eb3c`。

### 决定性结果
```text
idr0=4c017e71 idr1=6000004b idr2=00005111 groups=113 banks=75 pages=128
scr0=002f0406 gfsr=00000000
qup0 sid=5a3 no matching valid SMR
gpi0 sid=5b6 no matching valid SMR
ufs sid=0e0 slot=112 smr=800000e0 s2cr=0000004a type=0 bank=74
cbar=00010000 ctype=1 vmid=0 cba2r=00000001 sctlr=00000000
ttbr0=0 tcr=0 fsr=00000400
```
- QUP/GPI 在 XNU 下没有有效 SMR，不能假设 Android 的 `0x40000000–0x4fffffff` 映射仍存在。
- UFS 的 bank74 是 `SCTLR=0 / CBAR=0x00010000 / CBA2R=1` 的共享 bypass 上下文；slot112 必须保留。`FSR=0x400` 是既有状态位，本轮没有清 fault。
- yudi UEFI 继承 Palima `PlatformSec.c`：除显示 SID 外，`ArmSmmuDetach` 会将其他流置 FAULT、使 SMR 无效并释放未保留 CB，与 QUP/GPI 无有效 SMR 的实测一致。

## C180（构建中，SE DMA 单变量验证）

- 新增 `scripts/YudiSmmuBypass.h` 纯规划器和 `scripts/test-yudi-smmu.py` 7 项主机测试：固定 C179 几何、UFS slot112/bank74 必须存在且 ready、QUP 精确 SID 无冲突、拒绝 masked/fault 重叠、无空闲 slot、非 bypass bank 和超过 36 位的 DMA。
- 新增 128 KiB 物理连续 TX/RX 缓冲（各 64 KiB），`kIOMemoryMapperNone`、物理地址限制在 36 位内，使用 `dc cvac/civac/ivac` 显式维护缓存；描述符和映射常驻。
- 仅在 `yudi-spi-dma=1 && fifo_disabled` 时启用；规划成功后只写 `S2CR=74` 和 `SMR=0x800005a3`，先 S2CR 后 SMR 并读回；不重配/释放 bank74，不修改 UFS slot112，不做 global reset/TLB 操作。
- 启动配置 `yudi-spi=3 yudi-spi-dma=1 yudi-spi-mux=1`，无固件下载、无 HID、无 `yudi-smmu=1`。首轮只看 init/clock/setup/loopback/txonly/rxonly 和 DMA 状态；若失败，保留 `SE_DMA_*`、M_IRQ、FSR/FAR，不盲目重试。

## 第 12 轮（2026-12-05 17:31–18:20，C180/C181/C182：DMA 打通与首帧）

### C180：SE DMA 与 QUP bypass 成功
- 新增 `YudiSmmuBypass.h` 和 7 项主机测试，固定 C179 几何：113 SMR、75 CB、128 global pages；必须存在 UFS slot112/SID e0/bank74 且 bank 为 `CBAR=00010000 CBA2R=1 SCTLR=0`；拒绝 QUP 重叠/masked/fault、无空闲 slot、非 ready bank、超过 36 位 DMA。
- 分配 128 KiB 物理连续 TX/RX，`kIOMemoryMapperNone`，物理地址低于 36 位，显式 `dc cvac/civac/ivac`；只写 `S2CR=74` 与 `SMR=800005a3`，不动 UFS slot112 或 bank。
- C180 session `8788F53C`：`yudi-dma sid=5a3 slot=0 bank=74 phys=849fd2000`；GENI init/clock/setup 全部 rc=0；loopback rx=`5aa50ff0`；TX-only/RX-only rc=0，无 AHB error，UFS/Data 正常。
- kernel `c4815677…`，vendor_boot `acfd8294…`。

### C181：真实 NT36532 识别成功
- `nvtOpen()` 在 `spi.use_dma=1` 时改用 `busXfer`，位翻转仅作 fallback；新增源码门禁。
- C181 session `671510DC`：`read rc=0 id=200000326503`、`identify rc=0 map=NT36532-cascade cascade=1`，证明真实触摸 IC 的 GENI DMA 协议通路可用，不只是 loopback。
- kernel `c3b73a2e…`，vendor_boot `758b3ae5…`。

### C182：首次真实 CRC 点帧与 HID 发送
- DMA 模式跳过 stage4–8 的旧引脚扫描和 stage9 前的 GPIO16–19 重配，避免抢走 SE4 引脚；启动恢复 `yudi-spi=10/nvt-lib=1/touch=1/hid=1`，保留 `yudi-spi-dma=1`。
- kernel `9fc874d16b16ee94348e4c48d6af66ad32a9b7af950e736a3f1c8b0c3c755ffb`；vendor_boot `38f3d616fc38cfb1512390d0b39c931557eb672d2fd17223fc8d7eb1f1bcdce4`。
- 第一次 session `3785B8A7-829C-4C9A-9B4E-65A11EE5804E`：下载约 0.9 s，`reset=a0`、fw info 正常；没有再出现固定 2–3 秒 FD。`report 91` 起大量 `crc=1 rec=0 n>=1`，坐标/压力/ID 合理，`seq` 持续增长；HID `real frame=201 reports=201 fails=0 ups=13`，最多 n=5。
- 用户称锁屏无可见响应；原样复测 session `6E252396-D21A-4CCA-8145-E4C5674C6731`，再次出现大量真实点帧、ID0/ID1、最多 n=4 和抬起，`real frame=451 reports=451 fails=0 ups=42 dropped=0`。用户观察：打印阶段触摸会引起日志变化，进入锁屏后屏幕不随触摸变化。
- **结论：固件/SPI/DMA/报告解析与 `IOHIDDevice::sendReport` 已打通；不能把 reports=N 当作 backboardd 已处理。** 当前阻塞是 HID 事件是否从 DriverKit/IOHIDEventDriver 到达用户态，以及之后的坐标/显示映射。
- 两次日志均只有 `DK: AppleUserHIDEventDriver waiting for server com.apple.driverkit.AppleUserHIDDrivers…`，未见 server ready/start 成功或超时；采样窗口未到既往约 120 s 用户态超时。

### C183（构建中）
- `YudiTouch.cpp` guard 每 5 s 记录事件驱动 state/registered/PrimaryUsagePair/HIDServiceSupport/class/parent；不再在找到驱动 10 s 后提前停止状态观察。
- 增加 `yudi-home-test=1`：HID 启动 20 s 后发送一次既有 Consumer Home，用“Home 是否有效”区分整条 HID 用户态链路与 digitizer 描述符/坐标问题。
- board 移除仅合成自动手势使用的 `yudi-touch-delay=20`，参数 991 字节；保留 root/Data/noidle/backlight，无 data-reset/prst。
- 原始 21H461 kernelcache 导出表中没有 `IOHIDEventService`、`IOHIDEventServiceUserClient`、`IOHIDEvent` 等符号；不能未核对 ABI 就直接绑定 nx769j 的 iOS16.7 内核 event-service 实现。

### C183 上机结论（session E5065E43，HID 托管根因证据）
- vendor_boot `f4a4c1a9627a766ae4155e85f3c35130d7da7adec5d60b0bc7581384aaf9b5c2`，kernel `526433403adbac504ca81e61005ad067e8ea2cb17e37e37d127f01f600e93398`。
- 一次性 Consumer Home 已调用 `yudiHome()` 并记录 `status=00000000 pairs=1`；用户确认锁屏完全无变化。真实触摸仍持续有 CRC 帧和 HID send 成功（后续 `reports=353 fails=0`）。
- 事件驱动从 +2 s 到 +40 s 始终：
  `class=AppleUserHIDEventService parent=IOHIDInterface state=00000000 registered=0 pair=1 hid-support=0`。
- 约 120 s 后：`DK: AppleUserHIDEventDriver … user server timeout`。
- **结论：当前阻塞在 DriverKit 用户态 server / AppleUserHIDEventService 未启动和注册，不是触摸坐标、多点 ID、压力或 HID 报告格式。** Home 与 digitizer 同时无效，且服务未注册，不能通过调整坐标变换解决。
- 后续不要再把 `yudiSendReport rc=0` 或 `real frame=N` 当作 backboardd 已处理。需要先取得 `registered=1/HIDServiceSupport=1` 或改用不依赖该 server 的内核事件发布，再进行坐标/方向验证。
- nx769j `package/hid/` 提供 iOS16.7 的 `IOHIDEventService + UserClient + Queue + IOHIDEvent` 参考实现；sheng `HidInputProbe.cpp` 也强调 backboardd 对 `Built-In/DisplayIntegrated/PrimaryUsage` 的过滤。但直接移植前必须核对 iPadOS17 IOHIDFamily 的 ABI/序列化，不能复制 iOS16.7 偏移。

### C184：组合 HID + `dk=0` 内核事件驱动（已构建，待上机）
- 从 C183 同一 `IOHIDFamily` 指令哈希 `7e4c5104…` 的 prelink 候选解析 `_PrelinkInfoDictionary`：21H461 没有 Digitizer/Touch Screen personality；`IOHIDEventDriver` 只有键盘 `1/6、1/7`、按钮 `11/1`、sensor `0xff0c/3`、FIFO Consumer `0xc/1`，另有 game-controller `1/5、1/4`。因此仅设置 `dk=0` 仍不足以接管纯 digitizer。
- 同一 OS（21H461）的 `sirius` 记录和真机证据 `sirius-touch-hid-20261029-combined.log` 证明：组合键盘+触摸设备在 `dk=0` 下由内核 `IOHIDEventDriver` 接管，guard 将服务发布为 `0x0d/4` 后 Setup 可响应触摸。
- 本仓最小实现：`YudiTouch.cpp` 始终发布键盘 report 1、Consumer Home report 2、十点 Touch Screen report 3；真实点帧和旧合成手势均使用 62 字节 ID3 报告。`IOHIDDevice::start` 前设置 `HIDDefaultBehavior` 与 `DigitizerCollectionDispatch`。`yudi-touch-hid=1` 只决定真实点帧线程，不再决定描述符布局。
- `board.toml` 增加 `dk=0`，参数总长 996 字节；其余 C183 SPI/DMA/root/Data/noidle/backlight 参数不变。`dk=0` 会禁止其他 DriverKit personality，仅用于本轮诊断启动。
- 验证：15 项 NVT/HID 测试、7 项 SMMU 测试、5 项双系统测试通过；`git diff --check`、TOML 解析和 `porting-record.py check` 通过。完整内核构建 `rc=0`、日志 `error:` 为 0，YudiTouch vtable/207 槽位/绑定检查通过，build-report 的 `source_sha256=2774538f43e3250d21c6e564b6f3169420ceafd8a0b583ccb41f6a52f8f7d735`。
- C184 out：kernel `aab7f000ecbdf6bc48a2f66ab447492f7bb8491695dc375e7133d6cd39af2f20`；payload `1b5f98601836ae0c5d1961224c3506f9c4d589cd143868f82ed765fe9ada5ee9`；vendor_boot `27680a13a227866f4ca8ff9ec4f4c76c1b98b91a5b1cebb145b09a8775c32f2c`；boot 仍为 `6a289a1e…`。打包日志的 kernel args 已确认含 `dk=0`。
- **C184 已上机验证（session `2A258661-3431-4210-AD7C-11A7E9D3AA2D`）**：boot args 含 `dk=0`；`IOHIDEventDriver` 取代 `AppleUserHIDEventService`，启动约 5 s 后 `state=0000001e registered=1 pair=1 hid-support=1`，无 DK wait/timeout。backboardd 打开该事件服务，Consumer Home 使锁屏跳过，用户确认滑动有响应；真实点帧持续发送且 `fails=0`。至此 HID 事件通路阻塞已解除。
- 坐标尚未完成校准。session `82132CC3-B2F4-46BD-AEBA-1B6CB53601C1` 的快速五点测试只形成 3 个接触：用户确认第一下按右下，原始 `(28220,17755)`；随后左上角 `(280,119)` 和中心 `(13147,8931)`。这些点接近各自物理角/中心，未显示 X/Y 交换、反转或明显缩放错误；右上/左下未形成有效接触，且用户主观反馈点击位置仍有偏移，需按屏内、非边缘的每点三次采样继续核对。
- 无 Home 键设备的最终输入不依赖诊断用 Consumer Home：后续应关闭 `yudi-home-test`，使用全面屏底部手势；若边缘手势失败，再核验并实现目标版本的 `FromEdgeTip` 事件掩码。Home 诊断现有 `yudi-home-delay-ms`（默认 20000）、`yudi-home-retries`（默认 3，上限 5）和 `yudi-home-retry-ms`（默认 10000）。
- 坐标顺序仍未完成解释。session `3E57358B` 中用户声明的顺序为左上、右上、右下、左下、中心，但原始点依次位于右上、右下、左下、左上、中心，形成一组待验证的 90° 对应；设备方向的口头确认出现过反复，因此不能把该变换视为已证实结论。当前 HID 日志为 `gyro=0 accel=0`，没有陀螺仪/姿态事件证据；陀螺仪只能影响 UI 方向状态，不能直接改写 SPI 原始坐标。
- session `261050D8` 与 `93504999` 均为 `crc=0`、零有效点，不能用于坐标校准；同镜像重启后的 `3E57358B` 恢复真实 CRC 点帧。该间歇性固件启动/出帧问题独立于 HID 描述符和坐标变换，后续需比较下载、reset 状态和 mcap/evt 证据，不能靠反复刷机或盲目改坐标解决。
- C185 增加可回退的 `yudi_hid_map_point` 与 `yudi-touch-rotate=<0|90|180|270>`，默认 0；真实按下、抬起和合成手势共用该变换。当前 board 为验证 90° 假设设置 `yudi-touch-rotate=90`，并暂时移除 `yudi-ufs-bench=1` 以保持 1000 字节启动参数。18 项主机测试通过。
- C185 已上机，vendor_boot `01d7860381319ab2f0052a614727464ea046f6eef4aa65610db9ab879adc870d`，kernel 见构建记录；session `73A2167D-4424-411F-937C-53CD45317CC8` 确认 `yudi-touch-rotate=90`、`IOHIDEventDriver registered=1/HIDServiceSupport=1`、436 行有效点报告、后续 `real frame=501 reports=507 fails=0`。用户反馈“好像点击位置正确了”，并已尝试配置平板；尚需屏幕照片和明确点位确认边缘精度、多点与全面屏手势，不能据此宣称触摸全部完成。
- C185 session `49F67215-9B37-484A-A851-742025AEC465` 再次出现 `crc=0/n=0`、零有效点；HID 仍注册，证明该轮失效不是 90° 坐标变换导致。成功与失败会话均可见一次 FD stuck 后的重新下载，现有代码只允许一次；但失败后期还存在 `ff00`/CRC 异常，不能简单归纳为缺少重试。
- C186 仅增加诊断：最多 8 条后续 `crc-fail` 原始转储，以及 `recovery download/running/status` 返回码；不改下载、恢复或坐标。19 项 NVT/HID、7 项 SMMU 测试与完整构建通过。kernel `a3a378a94375640b5100ce3f8b53a7b4cecc91b443e4c50f2ab292d71aad4f3e`，vendor_boot `1dfb14c9b345e3e90b1cf409c426a0355756a3685f34f104e7a67e7183de8aa5`，payload `e0d249578a021636f285b6d170c67b71d58b424a482308024a00dd56455a6181`。
- C186 session `31B90A22-7459-4D00-9D90-38B9319C3193`：后期消息环保留约 457–696 s，**1945 条有效点摘要全部 crc=1，无 crc-fail、无 recovery download**；`real frame` 至少 6501，`reports=6507 fails=0 ups=198 dropped=0`，`IOHIDEventDriver registered=1/HIDServiceSupport=1`。用户确认可以触摸并操作 Setup。长时间停在“传输 App 与数据”不是触摸/CRC 故障；无 kernel panic/init died，`watchdogd` 约 543 s 有一次异常但未证明与 Setup 等待有因果关系。下一步应先让 Setup 走“不传输/设为新设备”路径，并单独查用户态初始化与网络，而不是继续改触摸坐标。

### C187：实体按键 HID 已验证，上滑 Home 兜底待上机
- 复用 UEFI `YudiKeypadDeviceLib.c` 的 yudi 事实：SPMI core `0xC400000`、observer `0xC440000`、map `+0x2000`、758 APID、PON PPID `0x013`（pwrkey bit7、resin bit6）、PM8350 GPIO6 PPID `0x18D`（低有效 bit0）。XNU 侧以 20 ms 轮询 RT_STS，不清中断/不配置 PDC；首次成功读取作为基线。
- Consumer report 2 扩展为 Home bit0、Power bit1、Volume Up bit2、Volume Down bit3；`yudi-buttons=1` 启动线程。主机构建测试直接调用生产 `yudi_button_mask`，覆盖空闲、单键和多键。
- session `68BAD7CB`：PON APID 407、GPIO APID 434，基线 `pon=10 gpio=01 mask=0`；电源 `0↔2`、音量加 `0↔4`、音量减 `0↔8` 的按下/释放均 `rc=0`。用户确认电源键每次都能点亮/熄灭屏幕；音量键没有 UI，但不能据此判为 HID 失败，音频输出/音量服务另查。
- 自动 `yudi-home-test` 已从 board 移除，避免无人操作时反复 Home；真实触摸和按键 Home 位保留。
- 新增 `yudi-swipe-home=1`：以旋转后的 HID 坐标按 contact ID 记录起点，底部 15% 内开始、2 s 内向上至少 25%、横向位移不超过纵向一半时，在抬起阶段发送一次 Consumer Home。该兜底用于解锁/回 Home，不等于完整全面屏多任务手势；完整边缘导航仍需验证 `FromEdgeTip`。23 项主机测试通过。
- C187 最终镜像 kernel `383d5e4e433945a693481847f9275adbcdf0f7eb8625dec2b1a64e9013484bad`、vendor_boot `f67cb7d917e9ca16f898657bcd81790539c0b8c50719ad2e4045f9de3c1b6c49`、payload `b0861ae670fa8870171289c3610402bc2c1c30af0c31b8df4022466b1fd3a5eb`。2026-12-05 23:54:47 冷启动刷 B 槽后，用户确认底部上滑成功解锁/回 Home。电源键在 C187 前一镜像已验证可稳定亮灭屏；尚未验证深度平台睡眠、长时间熄屏后的唤醒、完整多任务手势和音量 HUD。

### C188：长时间运行后上滑失效，定位为触摸扫描停死
- session `72E8C87C`（C187，日志约 1727 s）：`IOHIDEventDriver registered=1 hid-support=1` 一直保持，`real frame` 至少到 401、`fails=0/dropped=0`；224–524 s 共记录 7 次 `bottom swipe home`，起点均在底部区域且判定通过。因此本轮后段“上滑失效”不是坐标旋转、手势阈值或 HID 注销。
- 首次异常在约 431–443 s：有效点和 `ff` 空帧后出现 FD，443.997 s 执行唯一一次重下载，`rc=0 running=0 state=a1 status=0`。515–524 s 恢复真实点帧，524.032 s 再次成功识别底部上滑。
- 约 622–626 s 后 `native_touch_seq` 停在 1292，最后真实触点在 523.957 s；626.358 s 记录 `stuck fd`，但旧代码的 `recoveryTried` 一次性开关阻止第二次下载。更关键的是，四个扫描诊断窗口从 626.78 s 起连续 574 个样本 `d=0`、sum 恒为 `2084,2085,0,8268`，直到日志结束；此前整段正常运行最多连续 2 个 `d=0` 样本。该证据证明后段是固件扫描/报告停止，不是用户态手势不响应。
- 电源键线程在 1715–1722 s 仍报告 `rc=0`，并触发 `request_power_change`，说明 SPMI 轮询和系统仍存活；645/718 s 及之后多次亮灭屏没有触发任何触摸重下载。stock `nvt_ts_resume`（此前反汇编记录为 0xc6b0 下载、0xc6bc 等 A1）会在面板 resume 时重下载；XNU 当前没有面板亮灭通知接入，故不能把亮屏视为已经恢复触摸。
- C188 修改 `YudiSpi.cpp`：将一次性 `recoveryTried/stuckRun/esdRun` 改为 `NvtRecoveryState`。连续 10 个 `fd/fe` 或 `77` 仍触发恢复；连续 6 个扫描窗口 `worst=0` 新增为扫描冻结判据。每次恢复后必须出现真实触点，或连续 3 个有变化的扫描窗口，才允许下一次恢复；失败后不满足重新武装条件，避免无限下载。每次重下载后清空连续计数并重建 mcap 比较基线。
- 新增 6 项 `RecoveryPolicyTests`，先在缺少生产策略时观察到失败，再验证单次触发、无有效恢复不循环、触点/扫描活动重新武装、普通帧清零 FD 计数及偶发扫描变化不误触发。连同 NVT/HID/坐标/手势/按键共 29 项主机测试通过。
- C188 镜像：kernel `37846a819bdaf9e70c79726734bd3d2f83e90a9939e012c2dfa48c51b423b8b5`、payload `157094b9af448cf51fdaec0834a67c4621a8eb7c985131e223227a5e7a5364ad`、vendor_boot `6c198d8606b425de9f94694e45648d223068bf177f8d9b1680eec1cbf5ce4205`、boot `6a289a1e09bd302410e07fba016f41bba7d2ffcbd15ff7f098067cd5e1a4c8e7`。完整 kernel 构建 0 错误，29 项主机测试、`git diff --check` 和 `porting-record.py check --device .` 均通过。
- 待上机验证：保持长时间运行并重复熄屏/亮屏，期望看到 `recovery reason=... attempt=...` 后重新出现 `crc=1 n>=1`、`native_touch_seq` 增长和上滑 Home；若重下载成功但扫描仍冻结，下一轮应接入 stock 对应的面板 resume 下载路径，并继续查固件/DSI 状态，不能把本恢复策略视为根因修复。

### C188 上机：多次恢复成功，但熄屏后普通 UI 输入异常
- 2026-12-06 02:03 冷启动 fastboot，B 槽刷写并启动 C188。session `9A402B18` 日志约 1289 s：`recovery reason=watchdog attempt=2/3/4/5` 共 4 次，`recovery download rc=0 running=0 state=a1 status=0` 全部成功。这证明“恢复后重新武装”的策略已在真机工作，不再是一次启动后只能恢复一次。
- 最终统计：1482 条报告摘要中 1062 条为有效点报告，`native_touch_seq` 从启动增长到 3594；1289 s 时扫描窗口仍持续变化，没有连续 3 个 `d=0`。`real frame` 至少 1201，`reports=1279 fails=0 ups=173 dropped=0`，`IOHIDEventDriver registered=1 hid-support=1`。无 `crc-fail` 原始转储。
- 用户操作：首次“iPad 尚未设置”弹窗出现时可以点击；约 536 s 第一次自动熄屏、580 s 点亮并上滑解锁后，后续普通点击/滑动没有可见反馈。电源键亮灭屏和锁屏底部上滑仍可触发 Consumer Home；弹窗会在解锁后重新出现。不能把 Home 手势成功等同于普通 touch 事件已派发到当前窗口。
- 原始轨迹在 1269–1274 s 仍有 ID0 的 `event=1/2`、坐标移动及 `ff` 空帧，说明失效报告并非 SPI 无点或缺少全部抬起。部分 watchdog 前最后帧仍为触点（尤其第 4 次恢复前），因此“异常重下载留下旧 Contact ID”是待验证假设，但不能解释无恢复时段的全部 UI 异常。
- 新的首要分界是第一次熄屏：此前可点击，此后普通 UI 无反馈。`request_power_change powerstate0/1` 多次出现，但 `native_legacy_pm_observed` 只累计不打印，尚不能确认显示 `setPowerState` 的 ordinal/返回值；守护线程也在 180 s 后停止更新 HID 配对状态。
- C189 仅增加只读诊断：`yudi-touch: post-180 registered/pair/hid-support` 每 5 s 输出；`yudi-display: pm call/stage/status/ordinal` 输出显示 PM 回调。不改配对、不重写属性、不改 HID 报告或电源状态。下一步据日志区分熄屏后的 HID 配对/服务变化、显示 PM 未完成与用户态窗口/Setup 阻塞。
- 已核对固定版本 `UniXNU/ShengHidInput@5f3a37ce`：其抬起帧同样使用 `Contact Count=slot`，也不发送额外零触点报告，因此当前计数方式不是与参考实现的差异，本轮不修改 HID 描述符或报告格式。
- C189 镜像：kernel `01573fa9e07fad706fd3f9f43c14a7b5288b8ff3f873d70784a6ea191606d4d0`、payload `cd6097030449341bd5f8cce182c94a25007630599bd1793b1db9931749c66610`、vendor_boot `b21af0fd9581382007e547551f70a43466970b3f977610b39164ff0253e2fa5f`、boot `6a289a1e09bd302410e07fba016f41bba7d2ffcbd15ff7f098067cd5e1a4c8e7`。构建 0 错误，29 项测试、`git diff --check` 和移植记录检查通过。

### C190：输入方案审计与键盘壳硬件取证
- session `56537163`（C189，约 1883 s）：`real frame` 至少 1801、`reports=1879 fails=0 dropped=0 ups=292`，多次 `bottom swipe home`；HID `registered/pair/hid-support` 全程保持。watchdog 恢复 attempt 3–6 均 `rc=0 running=0 state=a1`。Setup 进程没有崩溃/退出记录。用户复测确认：多次熄屏唤醒后，弹窗内“继续”和底层配置 UI 均可点击；选择“不传输任何内容”后的配置阶段像被禁用且右上角持续转圈，之后弹窗也可能不可点，但底部上滑仍有反馈。结论修正为：不存在稳定的“熄屏后全局触摸失效”，小窗口也不是已证实的焦点抢占根因；“不传输内容”后的 Setup/配置等待是独立用户态问题，本轮不展开。
- 官方输入方案对照：NT36532 的 SE4 SPI、9.6 MHz、GPIO21 IRQ、60×40 矩阵和三个固件均已记录；GENI DMA、CRC 帧、一致快照、十指 HID、按 ID 抬起、旋转和实体电源/音量键已落地。缺口是稳定多点与坐标精度、边缘 `FromEdgeTip`、完整导航/多任务、长时间扫描停死与面板 resume、音量 HUD/音频服务，以及键盘/触控板/Hall。
- yudi stock DTB 直接证据：`nanosic@4c compatible="nanosic,803"`，位于 `qupv3_se13_i2c`，运行时为 `/sys/devices/platform/soc/a94000.i2c/i2c-7/7-004c`；`irq_pin=GPIO50 flags=0x6001`、`reset_pin=GPIO83`、`status_pin=GPIO46`、`sleep_pin=GPIO42`、`hall_n=GPIO10`、`hall_s=GPIO23`。运行时 `/proc/interrupts` 确认 `msmgpio 50 Edge 8030_io_irq` 和 `msmgpio 46 Edge 8030_io_wakeup`。触摸 Novatek 在另一路 SE4 SPI，二者不能混用车载地址/引脚。
- 官方 Android `AQ3A.250226.002 / OS3.0.6.0.VMHCNXM` 下，键盘连接后存在四个虚拟 HID：`0006:15D9:00A3` Keyboard、`0006:15D9:00A2` Mouse、`0006:15D9:00A1` Touch、`0006:15D9:00A4` Consumer；输入名分别为 Xiaomi Keyboard/Mouse/Touch/Consumer。Keyboard 有标准键码、MSC_SCAN 和 LED；Touch 是 `INPUT_PROP_POINTER`，8 个 MT slot，逻辑范围 2879×1799；另有 `xiaomi-hall` 的 `SW_LID`/`SW_TABLET_MODE`。驱动模块为 `/vendor/lib/modules/nanosic_driver.ko`，Hall 为 `xiaomi_hall.ko`。
- 固件 `/vendor/etc/Keyboard_Upgrade_0x21.bin` 已提取到 `logs/keyboard-stock/Keyboard_Upgrade_0x21.bin`：107264 B，SHA-256 `fc9268e889240ddcf414e32664f295bc51cc4f73cdd8c99c0c83f007f4cfb9fc`。文件开头为 ARM 代码，不含 sheng WN8030 的 `NANO IC` 头，不能直接套用 WN8030 的 RAM 下载命令。
- MiCode `pipa-t-oss` 公开了同族 `drivers/input/keyboard/nanosic_driver{,_v2}`：I2C 0x4c，一次读 68 B，帧头 `57 seq type`；`0x05` 键盘报告 9 B、`0x06` Consumer 报告 3 B、`0x02` 鼠标 8 B、`0x19` 触控板 21 B，后续字节直接作为 HID report。该解析与 `UniXNU-sheng@516a7804` 的 Wn8030 常量一致，可作为 yudi 首轮只读取证参考；yudi 的坐标范围、Y 方向、手掌 confidence、attach/auth 和固件升级命令仍需实测，不能照搬 pipa 的 2879×1799 或 sheng 的 3047×2031。
- iPadOS 键盘壳 HID 必须以 `KeyboardCover.cpp` 为准：同一 IOHIDDevice 提供 Keyboard(1/6)、Touch Pad(0x0d/5)、Finger(0x0d/0x22)，Finger 为 Physical collection；X/Y 使用厘米 unit `0x11`，SurfaceDimensions 由物理范围推导；Keyboard Power usage 0x66 同时作为 input/feature，折叠/合上时报 0。首轮先接收并记录原始键盘/触控板报告、测量真实坐标范围，再实现该描述符、Y 变换、手掌策略、CapsLock LED 和 Hall 门控。暂不实现 WN8030 固件下载或 MiAuth。

### C191：nanosic 只读 I2C 探测，先修复三处板级配置
- 新增 `YudiKeyboardProbe.cpp`、`NanosicFrame.h` 和 `build-yudi-keyboard.py`：只轮询 68 B 帧、统计类型与触控板范围，不发布 HID、不下载固件、不做 MiAuth。`yudi-kb=1` 启用；为腾出启动参数，`yudi-touch-rotate`/`yudi-swipe-home` 分别缩短为 `yudi-rot`/`yudi-swipe`，旧名仍兼容。键盘库复用背光归档中已 force-load 的 `GeniI2c.o`，避免重复符号；`configs/yudi_defconfig` 显式加入 `libYudiKeyboard.a`。修改 defconfig 后必须重新执行 `unixnu defconfig yudi_defconfig`，否则 out 树 `.config` 不会更新。
- 首次 C191 session `F32166FB` 在启动早期出现 `cpu_signal failed in DebuggerXCallEnter`，未落盘 panic 文本。C191a 延迟 25 s 并增加阶段日志后，session `3E3EECC5` 得到完整 `Kernel data abort at pc 0xfffffff007a59514`；符号化和反汇编确认停在读取 GPIO83 配置（TLMM +0x53000）。原因是 `kTlmmSize=0x50000` 越界，C191b 改为 `0x60000` 后 panic 消失；新增 GPIO83 边界主机回归测试。
- C191b session `90155DB1`：GENI 识别为 I2C（`fw=00000303`），但所有读取超时。核对 `gcc-sm8450.c` 后发现 wrap1 的 M/S AHB vote 是 bit20/21，初版漏掉；C191c 补上 core2x18/core19/M20/S21/SE5 27。此后超时清理阶段出现 `status=40000002`（`GENI_M_ILLEGAL_CMD`），但首条命令仍是 `status=0`，不能把后续非法命令当作 NACK 或设备无应答。
- C191d/e 补全 GENI serial/DMA clock gating、default output、GSI/DFL 选择，并将 RCG 从背光的 GPLL0 选择 `1<<8` 改为同源 SPI 的 TCXO source0/div1 `|1`。session `652294E0` 实测 `rcg-cmd=0`、`rcg-cfg=00100001`、`clk=00000071`、`scl=00a0301a`，GPIO48/49 mux 后均为 `00000005`，SE5 halt `00004220`，但首条命令依然无 M_IRQ 状态。
- C191f 按 `nano_gpio.c` 时序主动驱动 sleep42/reset83：先低、reset 释放、再释放 sleep；日志两者 IO 均为 `3`（输出高），status46/irq50 为 `0`。session `C3DDD721` 仍是 `ok=0 bad=0 failed=48950 key/consumer/mouse/touch=0 x/y=-1`，没有任何有效帧。当前阻塞在 GENI 命令执行/总线层，而不是 68 B 解析或 HID。下一步应在首条命令前后记录 M_CMD0/M_CMD_CTRL/M_IRQ_EN/SE_IRQ_EN/TX FIFO、尝试单字节寄存器读与无效地址对照，并与 stock Android 的实际 GPIO/clock 状态或 `nanosic_driver.ko` 初始化序列逐项核对；在拿到 ACK/NACK 或真实帧前，不应实现键盘 HID 或断言固件协议不兼容。
- C191g session `59ED8AA2-DC5F-41FE-992F-FF0943C0F51A`（2026-12-06 20:02 启动）：GPIO48/49 CTL 已为 `00000087`（qup13、2 mA、pull-up），但 mux 后 IO 均为 `0`；50 ms 后 GENI `IOS908=0`，TLMM 输入仍为 0，因此驱动在发首命令前停止。这排除了“只是 GENI IOS 读取口径不同”，但还不能区分外部钳位与供电。
- 回到 A 槽 Android 确认 `7-004c` 仍绑定 `nanosic,803`，Xiaomi Keyboard/Mouse/Touch/Consumer 四个输入设备均存在，物理连接与 stock 协议栈正常。官方 `MiCode/Xiaomi_Kernel_OpenSource` 有 `yudi-t-oss`（当前公开 HEAD `202c7eaa`，2023 初版不含 nanosic）和 `pipa-t-oss`（含 `nanosic_driver_v2`）。后者 `nano_gpio.c` 只控制 reset/sleep/vdd GPIO；yudi DTS 没有 `vdd_pin`，实际 `vdd-supply=pm8350c_l13`、`dvdd-supply=pm8350c_l12`，不能套用 pipa 的 GPIO 供电。
- root recovery 只读取得板级事实：`/sys/kernel/debug/cmd-db` 明确列出 **`ldoc12=0x42e00`、`ldoc13=0x41500`**（不是按 PMIC 外设号推测的地址）；`rpmh-regulator.c` 的 VRM 布局为 voltage `+0`、enable `+4`、mode `+8`，两者 stock 初始值分别为 1800/2700 mV、`init-mode=4`（`REGULATOR_MODE_IDLE` → PMIC5 LDO LPM 原始值 4）。runtime DT 的 `apps_rsc` 为 `0x17a00000`、drv-2 `0x17a20000`、`qcom,tcs-offset=0xd00`，tcs 步长 672 B、命令步长 20 B，`qcom,tcs-config=<2 3 0 2 1 2 3 0 4 1>` 即 ACTIVE 组 TCS0–2。
- 经用户明确同意，在 recovery 中临时向 L12C/L13C debugfs `enable` 各写 1，再写 0，未改任何分区或配置。使能时 `use_count=1`、电压保持 1800/2700 mV，**GPIO48/49 立即由 low 变 high，status46/irq50/reset83 也由 low 变 high；关闭后全部回到 low**。这证明此前 SCL/SDA 双低是键盘壳两路 LDO 未投票/未供电导致，不是 TLMM 上拉或 GENI 输入路径故障。实验后两路均恢复 `enable=0/use=0`。
- C191g 代码新增单次 RPMh ACTIVE TCS 投票：仅在 trigger 未置位且 CMD_ENABLE 为空的 TCS0–2 上顺序提交 L12C 1800 mV/mode4/en1、L13C 2700 mV/mode4/en1，每条等 `CMD_STATUS_COMPL`，不清或复用其他 TCS；任一路失败即停止，不继续驱动 GPIO/I2C。投票后重新检查 TLMM 输入，再走原有 reset/sleep、GENI 准备和首命令诊断。新增 2 项契约测试，共 35 项通过；尚待真机验证 TCS 完成位和 ACK/帧。
- C191g session `9F3EBD24-9A13-4748-925B-C4B43F283651`（23:33:43 启动，vendor_boot `bf177d99…908f`）验证供电修复：六条 RPMh 命令均返回 `status=00010101` 且被判定完成；`supplies-on io48=1 io49=1 status46=0 irq50=0 reset83=1`，mux 后 `io48/io49=1`，GENI `IOS908=00000007`。这证明 VRM 地址、drv-2/TCS 布局、电压/mode/en 序列和完成位判断在真机可用。随后首条写后读命令 `cmd0=08009804`、`txlen=1` 正常启动，约 60 µs 后以 `irq=00000009`、`error_status=00000400`、`status40=0` 完成。按官方 `i2c-qcom-geni.c`，`BIT(9+GP_IRQ1)` 是 `I2C_NACK`，`BIT0=CMD_DONE`，因此这是一次有 CMD_DONE 的 NACK，不是此前的超时/控制器不执行。
- 官方 `nanosic_driver_v2/nano_i2c.c` 证实普通 68 B 读确实先发 1 字节 `client->addr`（0x4c）作为内部地址，再 repeated-start 读 68 B；写命令的首字节也同样是 0x4c。当前命令字的地址字段和 `STOP_STRETCH=BIT2` 与官方 GENI 对两段 msg 的设置一致。因此 C191h 增加三个独立对照：单字节写 0x4c、不带内部地址的直接 68 B 读、原写后读；供电/reset/sleep 后等待 350 ms，每项前重新 `geni_i2c_prepare()`，输出原始前 16 B 和完整错误状态，第三项后停止。新增直接读缓冲入口及 1 项测试（共 36 项），用于区分地址阶段 NACK、内部寄存器语义和 MCU 未就绪；尚未据此修改 HID 或帧协议。
- C191h session `A37AE42F-F45A-49B8-A065-F2D35DE6A6DB`：等待 350 ms 后，单字节写 0x4c ACK，直接 68 B 读和原写后读均 `result=1`（GeniDone）且无 I²C failure。首个空/状态包为 `57 seq 00 00 33…`；stock 日志也曾把这类包报为 `third_byte is null`。此前 C191g 的 NACK 发生在 reset 后仅约 135 ms，归因于 MCU 尚未就绪，而不是地址错误或 GENI 命令字错误。
- C191i session `3CA4EA5D-FCCC-474B-B009-8184D8DB45DC`（vendor_boot `c43fa4fb…6f52`）：持续约 130 s 轮询，最终 `reads=2450`、`ok=397`、`failed=0`，其中 keyboard=191、touch=206，触控活动范围 `X=270..2495, Y=61..1773`。用户说明日志阶段似乎有反应、进入桌面后感觉不到；此版本确实没有发布键盘/触控 HID，因此不能把桌面无输入解释为 I²C 无上报。
- 原始帧与官方解析进一步确认：frame 为 `57 seq marker` 后拼接的 report；每个 report 自带 HID Report ID，没有额外的两字节 seq 头（解析器预读 seq 后会把指针回退 3 B）。长度为 keyboard 9 B、Consumer 5 B（v2 实际步进，不是旧摘要的 3 B）、mouse 8 B、touch 21 B、vendor `0x22` 16 B、`0x23` 32 B。以 raw read 73 为例：偏移 3 的 `22` 后，偏移 19/28 是两个 `05` 键盘包，偏移 37 是 `19` 触控包。触控 21 B = ID + buttons + 3×6 B finger + contact count；finger 从包偏移 2 开始，flags/id/x-lo/x-hi/y-lo/y-hi，count 在偏移 20。诊断转储曾在最后一个仅 4 B 的 16 B 行越界读取栈数据，已按剩余长度补零并加边界约束。
- C191j 实现 `nanosic_walk_reports()` 和真实混合帧主机测试；`YudiKeyboardProbe` 将每个 `05/19` 包交给 `yudi_keyboard_cover_input()`。现有 `YudiTouch` IOHIDDevice 保留 ID1/2/3，追加 keyboard ID5 与三指 Touch Pad ID0x19：Physical Finger collection、厘米 unit `0x11`、exponent -2、logical max 2879/1799、physical max 363/214（363×214 mm），与 sheng 的 iPadOS SmartCoverServiceFilter 契约及 yudi stock DTS 物理尺寸一致。首轮不旋转、不改 Y、不丢 palm；Keyboard Power 0x66、CapsLock LED、Consumer/Mouse 转发和 Hall 门控尚未实现。39 项主机测试通过。
- C191j session `CA07BFB3-DC90-4935-8B71-6BEF71C38928`：用户实测**键盘有反应、触控板无可见反应**。日志确认 8 个 keyboard 包后有大量 `19` 包，触控范围随操作变化；原有触摸屏仍注册 `0x0d/04`、`HIDServiceSupport=1`。因此不是 I²C 中断、无坐标或键盘 HID 全链路失败。
- C191k session `B8DD292C`（vendor_boot `2f61d80f…dfd21`）增加 cover 专用提交计数：`coverReports` 超过 1680，`coverTouchReports` 同数，**`coverFails=0`、最后 `status=0`**，证明 21 B ID0x19 报告均被 `IOHIDDevice::handleReport()` 接受。HID ElementContainer 也列出 `Report ID: 25 input:168`，描述符长度正确。与此同时，唯一 event service 被触摸屏 guard 持续发布为 `usage=0d/04`，cover 与触摸屏共用该服务。
- C191l 据此把 cover 拆成第二个 `YudiTouch` 实例（`coverOnly` 成员，不是全局描述符开关）：只加载 keyboard ID5 + touchpad ID0x19，transport=`I2C`、product=`Xiaomi Keyboard Cover`、`DisplayIntegrated=false`；使用独立 `coverDevice` 和独立 HID 成功/失败计数，不启动触摸屏 guard、真实触摸屏线程或 Home 手势。主触摸屏仍只加载 ID1/2/3 并保留原 guard。新增拆分契约测试，共 40 项通过；待验证独立服务是否恢复光标/点按/手势。
- C191l session `93816526`：两个 IOHIDEventDriver 均启动，cover digitizer 元素计数 3、主屏 10，cover 报告仍 `fails=0`；用户实测仍只有键盘。故“共用 event service / usage 被触摸屏 guard 改写”也不是触控板无指针的充分解释。
- C191m 按 sheng 已验证路径加入三项差异：每指 `Y=1799-Y`（超过 1799 先钳位）；tip=1 但 confidence=0 的 palm 清 tip/in-range；Keyboard Power report ID7 的 input/feature、`getReport` 与启动 `{07,01}`。`getReport` 使用本 ABI 的 unsigned report type（feature=2），构建的 vtable 检查通过。41 项主机测试、完整构建通过，kernel `eb73ba9e7bbd9abd5cc7a2e140a4888bf97d2f205eafdaa331cb22434fa8c04f`、vendor_boot `a0e6a7b5849eeb703ae716cc92f9321a9bbeaaa8d51bd3c34e55e573c898c274`。
- C191m session `C4B173EC`：日志多次出现 `Set KeyboardEnabled value 1`，证明 Power 状态已被事件驱动接受；`coverFails=0`，原始触控范围扩展到 `X=17..2760, Y=0..1785`。用户最终详细反馈：**没有可见光标；锁屏下双指向右滑时屏幕出现左滑反应，其他点击/滑动无明显反应**。因此不能把该轮记为“触控板完整可用”，只能记为少量多指手势进入系统，普通指针/点按未成立。
- C191n（仅源码阶段，用户明确要求先不构建）：新增 8 B 相对鼠标 report ID `0x1a` 描述符与 `CoverPointerState`。`yudi-kb=2` 时，ID0x19 经同槽、同 ID、前后两帧均接触的状态机转为 X/Y 相对位移；双指纵向位移按 48 counts/step 转 wheel；按钮取原 report 的低 2 bit。`yudi-kb=1` 仍走 C191m 的绝对 Touch Pad 路径。`board.toml` 当前设为 `yudi-kb=2`。两项 CoverPointerTests 已单独通过，Python AST、TOML 解析和 `git diff --check` 通过；**未跑完整测试、未全量构建、未生成/刷写 C191n 镜像**。
