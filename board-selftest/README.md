# ESP32-S3 板级功能测试固件

对应 EasyEDA 工程「基于 ESP32S3 的电子水晶球」（ESP32-S3R8，8 MB Flash，8 MB Octal PSRAM）。
四个功能测试通过 Kconfig 独立开关，可单选或全选，互不影响。

## 测试项与 Kconfig

`idf.py menuconfig` -> **Board Function Tests**：

| 菜单 | 开关 | 源文件 | 判定 PASS 条件 |
| --- | --- | --- | --- |
| 1. Wi-Fi antenna test | `CONFIG_TEST_WIFI` | `main/test_wifi.c` | 扫描到至少 1 个 AP（打印 RSSI/信道/SSID）；配置 SSID 后能连接并拿到 IP |
| 2. IMU test (LSM6DS3TR-C over I2C) | `CONFIG_TEST_IMU` | `main/test_imu.c` | I2C 地址 0x6A 有 ACK，WHO_AM_I = 0x6A，周期输出加速度/角速度 |
| 3. LCD test (ST77916 360x360 QSPI) | `CONFIG_TEST_LCD` | `main/test_lcd.c` | 初始化成功、整屏彩条传输完成、背光点亮 |
| 4. I2S audio test (MAX98357A) | `CONFIG_TEST_I2S` | `main/test_i2s.c` | 通讯模式（默认）：固定次数 DMA 写入全部成功；音频模式：扬声器持续输出正弦音 |
| 5. TouchKey test (GPIO6) | `CONFIG_TEST_TOUCH` | `main/test_touch.c` | 触摸控制器/通道初始化、初始扫描与阈值校准成功，打印 benchmark/smooth/delta 并响应 PRESSED/RELEASED |
| 6. Battery ADC test (GPIO4) | `CONFIG_TEST_BAT` | `main/test_bat.c` | ADC1_CH3 初始化与校准成功，读到非 0 电压并周期打印 VBAT |
| 7. HTTP client test | `CONFIG_TEST_HTTP` | `main/test_http.c` | 连上 Kconfig 配置的 Wi-Fi 后 GET 配置的 URL，状态码 2xx/3xx |
| 8. USB CDC test | `CONFIG_TEST_USB_CDC` | `main/test_usb_cdc.c` | USB-Serial-JTAG 驱动安装成功并检测到主机连接（SOF），可选回显 |

各测试内部引脚、频率、参数均可在对应 Kconfig 菜单修改；CMake 按 `CONFIG_TEST_*` 只编译启用的 `.c` 文件。
（依赖组件在 `main/CMakeLists.txt` 中无条件声明：IDF 组件依赖解析早于 Kconfig 生效，条件 `REQUIRES` 会被丢弃。）

## 硬件引脚（来自 EasyEDA 网表）

| 功能 | 信号 | ESP32-S3 GPIO | 电路说明 |
| --- | --- | --- | --- |
| Wi-Fi | 板载 2.4G 天线 E1 | LNA_IN | C1 8.2pF + L1 1.3nH + L2 39nH 匹配 |
| IMU LSM6DS3TR-C | SDA / SCL / INT1 | 17 / 18 / 16 | R13/R14 4.7k 上拉到 3V3；SA0=GND -> 地址 0x6A；CS=3V3 (I2C 模式) |
| LCD ST77916 (BOE1.8) | SCLK / D0 / D1 / D2 / D3 / CS / RST | 15 / 10 / 11 / 12 / 13 / 14 / 9 | QSPI 40 MHz，串联 22R |
| LCD 电源 | LCD_IOVCC 使能 | 8 | Q2 P-MOS，**低电平导通** |
| LCD 背光 | LCD_LEDK 开关 | 7 | Q1 NPN，**高电平点亮** |
| I2S MAX98357A | BCLK / LRCLK / DIN | 41 / 42 / 40 | 串联 22R；接功放 14/16/1 脚 |
| I2S 功放控制 | SD_MODE | 39 | 经 R28 22R；拉高使能 L/2+R/2 |
| I2S 功放电源 | PA_3V3 使能 | 1 | Q3 P-MOS，**低电平导通** |
| 扬声器 | OUT+ / OUT- | CN2 1/2 脚 | 2pin PH2.0 座 |
| TouchKey | 触摸焊盘 U9 | 6 | 铜箔触摸点 -> R25 510R -> GPIO6（触摸通道 CH6） |
| 电池电压 BAT_ADC | VBAT 1:1 分压 | 4 | VBAT — R9 100k — GPIO4 — R12 100k — GND，C26 100nF；ADC1_CH3，VBAT = 引脚电压 ×2 |

> 参考工程 `example-esp32s3-echomouth-boe18-mini` 中 `BOARD_SCR_PWR_EN_ON_LEVEL=1`（GPIO8 高有效），
> 但本板 EasyEDA 原理图 Q2 为 P-MOS 栅极接 GPIO8，应为低有效，因此默认 `CONFIG_TEST_LCD_PWR_EN_ACTIVE_LOW=y`。
> 若屏幕不亮可先核对 Q2 实际贴装/极性，并在 menuconfig 里翻转该选项。

## 使用方法

```bash
idf.py set-target esp32s3
idf.py menuconfig          # Board Function Tests 中勾选要测的项目
idf.py build flash monitor
```

串口 115200（UART0 + USB-Serial-JTAG 均输出）。启动后先打印各测试 PASS/FAIL，随后每 5 s 打印心跳。

- **Wi-Fi**：默认只扫描，每 10 s 重复一次（`TEST_WIFI_SCAN_INTERVAL_SEC`，0=只扫一次）。用手遮挡天线，最强 RSSI 应明显下降。要测连接则在 menuconfig 填 SSID/密码。
- **IMU**：每 200 ms 打印 `accel[mg]`、`gyro[dps]`；静止时 accel 某轴约 ±1000 mg，晃动数值变化。
- **LCD**：显示 8 条竖直彩条（白/黄/青/绿/紫/红/蓝/黑），背光点亮。
- **I2S**：`I2S test mode` 二选一：
  - `Communication only`（默认）：初始化 I2S TX 后写入 `TEST_I2S_COMM_CHUNKS` 个 256 帧 DMA 块（16 bit 立体声），校验每次写入返回 OK 且字节数正确，打印总字节数与耗时；不输出持续音频。
  - `Tone output`：1 kHz 正弦波（16 kHz / 16-bit stereo / 30% 幅度），扬声器持续发声。
- **Battery ADC**：`ADC1_CH3`（GPIO4），12 dB 衰减，eFuse 曲线拟合校准（无校准数据时回退 raw 换算），每次平均 `TEST_BAT_SAMPLES`（默认 8）次；每秒打印 `VBAT=x.xxx V (pin=..mV, raw=..)`，低于 3.3 V 标注 `[LOW <3.3V]`。`TEST_BAT_RATIO_X10` 默认 20（1:1 分压 ×2）。
- **TouchKey**：使用 IDF `driver/touch_sens.h`，通道 6（GPIO6）。启动时自动扫描 3 次取 benchmark，并按 `TEST_TOUCH_THRESHOLD_PERMILLE`（默认 20‰=2%）计算 `active_thresh`；之后每 200 ms 打印 `benchmark/smooth/delta/pressed`，手指触摸焊盘时打印 `>>> PRESSED`，松开打印 `<<< RELEASED`。误触发多则调大 permille，轻触不灵敏则调小。

注意：GPIO39~42 为 JTAG 复用脚，本板使用 USB-Serial-JTAG 下载/调试，因此可作普通 GPIO 使用 I2S；测试 I2S 时外部 JTAG 不可用。

## 目录

```
main/
  app_main.c              汇总打印、依次启动启用的测试、心跳
  Kconfig.projbuild       四项测试的独立开关与参数
  test_wifi.c             天线扫描 / STA 连接
  test_imu.c              LSM6DS3TR-C I2C 驱动（WHO_AM_I、104Hz 采样）
  test_lcd.c              ST77916 QSPI 初始化 + 彩条输出
  boe18_st77916_init.inc  BOE1.8 厂商初始化序列（取自参考工程）
  test_i2s.c              MAX98357A 电源/SD_MODE + I2S 标准 TX 正弦波
  test_touch.c            GPIO6 电容触摸（driver/touch_sens.h）
  test_bat.c              GPIO4 电池电压 ADC（1:1 分压，ADC1_CH3）
  test_http.c             Wi-Fi STA + HTTP(S) GET 连通性测试
  test_usb_cdc.c          USB-Serial-JTAG（USB CDC）连接检测 + 回显
components/
  esp_lcd_st77916/        ST77916 esp_lcd 驱动（取自参考工程 v2.0.2）
sdkconfig.defaults        esp32s3 / 8MB flash / Octal PSRAM 80MHz / Wi-Fi
```

## 排查提示

- 编译报 `CONFIG_TEST_xxx undeclared`：修改 Kconfig 后先删除 `sdkconfig` 再 `idf.py reconfigure`（或执行 `idf.py menuconfig` 保存一次）。
- LCD 无显示：确认 Q2 低有效（menuconfig 可翻转）、检查 FPC 排线与 `LCD_IOVCC`/`2V8` 电压。
- IMU 无 ACK：检查 GPIO17/18 上拉、U6 供电 3V3 与 SA0 接地（0x6A）。
- I2S 无声：确认 GPIO1 输出低（PA_3V3 有 3.3V）、GPIO39 为高、CN2 扬声器接触良好。
- Wi-Fi 扫描不到任何 AP：检查天线 E1 与 C1/L1/L2 焊接。
- 电池电压为 0 或明显偏差：检查 R9/R12（100k/100k）、C26 与 VBAT 供电；空载满电约 4.1~4.2 V，3.7 V 锂电池正常范围 3.3~4.2 V。
