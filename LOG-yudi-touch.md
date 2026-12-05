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
