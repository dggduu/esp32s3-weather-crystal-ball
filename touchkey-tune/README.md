| Supported Targets | ESP32-S3 |
| ----------------- | -------- |

# GPIO6 铜箔 TouchKey 调试与波形调参例程（含 Wi-Fi 影响测试）

板载触摸焊盘 U9 经 R25（510Ω）接 **GPIO6**（ESP32-S3 触摸通道 **CH6 / `TOUCH_PAD_NUM6`**）。
> 注意：**GPIO4 不是触摸脚**，本板 GPIO4 为电池电压采样 BAT_ADC（1:1 分压），本工程不使用。
触摸引擎使用 `espressif/touch_button` 所依赖的底层公开接口（`touch_button_sensor` FSM + `iot_button`），
并在其上实现了**设备端串口交互终端**和 **PC 端实时波形调参示波器**。

> 为什么没有直接调用 `iot_button_new_touch_button_device()`？官方封装把 `touch_button_sensor` 句柄藏在内部，
> 无法读取与阈值同单位的归一化触摸幅度，也不能方便地在线换阈值。本例程用其内部完全相同的 `touch_button_sensor + iot_button`
> 驱动结构，但自持 `s_sensor` 句柄，从而可以实时画波形并无损在线改阈值。

## 1. 烧录

```bash
idf.py -p COMx flash monitor
```

**上电/复位后约 1~2 秒内手指不要碰铜箔**：底层驱动会把参考值自动校准到约 5000 counts。

## 2. 设备端串口终端（任意串口助手 / `idf.py monitor` 均可）

串口参数：**115200 8N1**。启动后出现提示符 `touch> `，支持上下方向键翻历史、Tab 补全。输入 `help` 查看全部命令。

| 命令 | 说明 | 示例 |
| --- | --- | --- |
| `info` | 查看当前配置、瞬时幅度/原始值/状态、按压统计 | `info` |
| `threshold <值>` | 在线修改触发阈值（1~10000，无需重启、不重新校准硬件基准） | `threshold 120` |
| `long <ms>` | 在线修改长按触发时间（200~10000 ms，需大于 short） | `long 1500` |
| `short <ms>` | 修改松开后短按确认/连击窗口（50~800 ms） | `short 250` |
| `debounce <按下> <松开>` | 修改 FSM 消抖帧数（0~20，每帧约 11 ms） | `debounce 2 2` |
| `cal` | 重新校准硬件参考值（执行时务必不要碰铜箔） | `cal` |
| `stats_reset` | 清零按压次数和峰值记录 | `stats_reset` |
| `stream [ms]` / `stream stop` | 连续输出 `DATA` 数据行（供 PC 画波形），默认 20 ms | `stream 20` |
| `wave` / `wave stop` | **直接在串口终端里刷新单行 ASCII 波形**（无需 Python） | `wave` |

### 短按与长按判定规则

- 按住时长 **`< long_ms`**（默认 1000 ms）后松开 → 再经过 `short_ms`（默认 200 ms）无第二次点击 → 触发短按。
- 持续按住 **达到 `long_ms`** → 立即触发一次长按 `EVT long_start`，松开前不重复，松开后也不会再报短按。
- 串口事件行示例：
  ```text
  EVT down t=12345
  EVT up duration=150
  EVT short duration=150
  EVT long_start duration=1000
  ```
- 参数修改生效后设备会打印 `OK ...` 和 `CFG ...`，改阈值和消抖只重建 FSM 状态机，不会重新做 5000 基准对齐。
- **参数保存在 RAM 中，断电/复位后恢复 `menuconfig` 里的默认值**。调好后可用下方“参数导出”写入目标工程板级 `board_config.h`，或在 `idf.py menuconfig` → `Touch Button Example Configuration` 写入默认值再编译固化。

### 参数导出（复制到剪贴板）

调好阈值 / 消抖后，点右侧“工具”区 **`导出参数(复制到剪贴板)`**，即可把当前生效参数复制为
`BOARD_KEY_*` 宏片段（直接粘贴到目标工程板级 `board_config.h`）：

```c
#define BOARD_KEY_THRESHOLD 80
#define BOARD_KEY_DEBOUNCE_ACTIVE 2
#define BOARD_KEY_DEBOUNCE_INACTIVE 2
```

命令行模式：`python tools/touch_tuner.py --port COM5 --export` 会把同样的宏片段打印到标准输出。

## 3. PC 端实时波形示波器 + 调参工具

脚本位置：`tools/touch_tuner.py`

依赖：`pyserial`、`matplotlib`（GUI 模式需要）。本机 `D:\programming\must\python\python.exe` 两者均已安装，可直接运行。

```bash
# 指定 COM 口启动图形界面（只有一个串口时可直接省略 --port）
"D:/programming/must/python/python.exe" tools/touch_tuner.py --port COM5

# 自定义流采样周期（默认 20ms = 50Hz）
"D:/programming/must/python/python.exe" tools/touch_tuner.py --port COM5 --period 20

# 纯命令行模式（不需要 matplotlib，适合脚本批量调参）
"D:/programming/must/python/python.exe" tools/touch_tuner.py --port COM5 --cmd "threshold 120" --cmd "long 1500" --cmd "info"
```

功能说明：
- 打开串口时**不拉 DTR/RTS，不会复位开发板**，不会打断正在进行的校准。
- 检测到串口 REPL 就绪后自动开启 `stream`，显示两张图：
  - 上图：**归一化触摸幅度 `amp`**（与阈值同单位）和红色虚线**阈值线**，橙色点表示触发状态，**绿色竖线=短按事件，紫色竖线=长按事件**。
  - 下图：底层**原始计数 `raw`**。
- 右侧可在线修改并一键应用：阈值（含“自动建议阈值”）、长按时间、短按窗口、消抖帧数；还可在“校准向导”中重校准、在“Wi-Fi 影响测试”中开关 Wi-Fi 与射频负载、清零统计、清空波形和发送自定义命令。
- 若提示未找到串口，先确认开发板已连接 USB，且没有被 `idf.py monitor` 或其他串口助手占用（串口同一时间只能被一个程序打开）。

### GUI 新增功能（Wi-Fi 影响测试 + 校准向导）

**Wi-Fi 影响测试面板**（右侧）：
- `开 Wi-Fi` / `关 Wi-Fi` / `状态`：发送 `wifi on/off/status`，实时显示 `ON/OFF、conn、ip、rssi、负载、scans、tx`。
- 负载选择 `off / scan / udp` + 周期(ms) + `应用射频负载`：发送 `wifi load <mode> <ms>`。
- `自动 A/B 噪声对比 (wifi ab)`：按 off/on 时长与轮数发送 `wifi ab ...`，下方实时汇总每个阶段的 `avg/max/min/press` 以及 `Δavg/Δmax/Δpress`（`on` 相对 `off` 的变化）。
- 波形图中 Wi-Fi 开启时间段以**浅红色底纹**标出（对应 `EVT wifi on/off`），图例含 `Wi-Fi ON`；`EVT wifi got_ip/disconnected` 也会写入日志。

**校准向导**（`工具 → 校准向导`）：全程在 Wi-Fi 射频负载下完成并判定（若右侧负载选择为 `off` 会自动改用 `scan`，默认周期 200 ms；已有相同的 `started=1 + load/period` 负载则沿用）：
1. **开启/确认 Wi-Fi 射频负载**：查询 `wifi status`，按需发送 `wifi on`、`wifi load <scan|udp> <ms>`；`udp` 需要已连接 AP，否则提示改用 `scan`。
2. **在负载下重新校准硬件基准**：发送 `cal` 并等待 `OK cal done`（超时 10 s 报错），再等待基准稳定 1.2 s。
3. **解除 FSM 幅度限幅**：`touch_sensor_fsm` 在 ESP32-S3 单采样配置下会自动把正幅度限幅设为 `1.5 × threshold_active`（默认阈值 80 时 `amp` 最高只有 120），所以先临时发送 `threshold 10000` 并稳定 1 s，使后续测得的是未限幅的真实触摸幅度；失败或关闭向导会恢复原阈值。
4. **采集负载下底噪（4 s）**：静置采样，输出 avg/med/p95/p99/max 和 raw 均值。
5. **触摸采样（未限幅）**：以 `press_gate = max(40, 2×p99+10, 1.2×min(max,2×p99)+5)` 判定按下（需连续 3 帧超过门限），至少按住 0.35 s 后才判定松开；取所有 ≥ 门限样本的 p90 作为触摸峰值（抑制单帧毛刺），最长按压 3.5 s 自动进入下一步。
6. **计算并应用阈值**：`lower = max(20, 2×p99+10, 1.25×min(max,2×p99)+5)`（高于负载底噪），`upper = floor(触摸峰值×0.5)`（保证可靠触发）；仅当 `lower ≤ upper` 才下发 `threshold lower`，否则判 FAIL 并说明底噪相对触摸峰值过高，不再出现“阈值被设得比触摸峰值还高”的情况；下发后等待 1.2 s 让 FSM 生效。
7. **验证（Wi-Fi 负载保持开启）**：静置 2 s 检查无误触发 → 6 s 内按住焊盘触发 `ACTIVE`；同时校验 Wi-Fi 负载仍符合校准时的 `started/load/period`。PASS 保留新阈值；FAIL 自动恢复校准前的阈值。

向导运行期间自动确保波形流开启，结果同时写入主窗口日志；失败可点“重新开始”。

## 硬件调参经验

- 杜邦线建议 < 15 cm，远离 PWM/时钟线，避免与大功率负载共地干扰。
- 若空旷环境有毛刺导致误触：先试 `debounce 2 2`（抗毛刺），再适当上调 `threshold`。
- 若手指轻触不灵敏：看波形里 `amp` 峰值能达到多少，把阈值设为“静态噪声上限的 2~3 倍、且低于轻触峰值的 1/2”。

## 4. Wi-Fi 开启对触摸的影响测试

固件已集成 Wi-Fi（`main/touch_wifi.c`），可在**不重启、不重新校准触摸基准**的前提下运行时开关 Wi-Fi 并施加射频负载，用来观察 Wi-Fi 对触摸幅度/噪声/误触发的影响。

`menuconfig` -> **Wi-Fi Impact Test**：

| 选项 | 说明 |
| --- | --- |
| `TOUCH_WIFI_SSID` / `TOUCH_WIFI_PASSWORD` | STA 要连接的 AP（留空则仅空闲/扫描，不需要 AP 也能测射频影响） |
| `TOUCH_WIFI_AUTO_ON` | 上电自动开启 Wi-Fi（默认关闭，方便先采无 Wi-Fi 基线） |
| `TOUCH_WIFI_DEFAULT_LOAD` | `wifi on` 时的默认射频负载：`None` / `scan`（周期主动扫描）/ `udp`（周期 UDP 广播，需已连上 AP） |
| `TOUCH_WIFI_SCAN_PERIOD_MS` | 扫描负载周期，默认 300 ms |
| `TOUCH_WIFI_UDP_PERIOD_MS` / `TOUCH_WIFI_UDP_PORT` | UDP 广播周期（默认 20 ms，1024 字节/包）与目的端口（默认 9999） |

串口终端新增 `wifi` 命令：

| 命令 | 说明 |
| --- | --- |
| `wifi on` / `wifi off` | 运行时开启/关闭 Wi-Fi（关闭后射频停止；不重启、不重校准触摸） |
| `wifi status` | 打印 `started/connected/ip/rssi/load/scans/scan_aps/tx` |
| `wifi scan` | 单次扫描，打印 `count=<AP数> best_rssi=<dBm>` |
| `wifi load off` | 停止射频负载 |
| `wifi load scan [ms]` | 周期主动扫描（默认 300 ms），无需 AP，射频 RX/TX 持续活跃 |
| `wifi load udp [ms]` | 周期 UDP 广播（默认 20 ms），需先连上 AP，制造持续 TX |
| `wifi ab [off_ms] [on_ms] [cycles]` | 自动 A/B：先关 Wi-Fi 测 `off_ms`，再开 Wi-Fi（沿用当前 load 设置）测 `on_ms`，重复 `cycles` 轮（默认 5000/5000/2） |

`wifi ab` 每个阶段输出一行统计，便于直接对比：

```text
STATS phase=off ms=5000 samples=250 amp_avg=12 amp_max=38 amp_min=4 presses=0
STATS phase=on  ms=5000 samples=250 amp_avg=25 amp_max=120 amp_min=5 presses=1
```

`amp_avg/amp_max/amp_min` 为触摸归一化幅度（与阈值同单位，20 ms 采样一次），`presses` 为该阶段误触发/触发次数。若 `on` 阶段的 `amp_max` 或 `presses` 明显升高，说明 Wi-Fi 对该触摸焊盘/走线有干扰。

推荐对比流程（无 AP 也能做）：

```text
touch> wifi on
touch> wifi load scan 200
touch> wifi ab 5000 5000 3
```

已有 `stream`/`wave` 波形与 `tools/touch_tuner.py` 完全兼容：`wifi on/off` 会额外打印 `EVT wifi on` / `EVT wifi off`（以及 `EVT wifi got_ip` / `EVT wifi disconnected`），在波形日志中可见；也可以在 tuner 的“自定义命令”里直接发送 `wifi on`、`wifi load scan 200`。

说明：Wi-Fi 初始化只在第一次 `wifi on` 时进行（NVS/netif/事件循环），`wifi off` 调用 `esp_wifi_stop()` 关闭射频但保留驱动；触摸在 GPIO6，与 Wi-Fi 无引脚复用冲突。若幅度仍受射频耦合影响，属于 PCB 天线/电源/地回流耦合问题。
