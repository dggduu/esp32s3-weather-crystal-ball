> maded by Deepseek v4.1 flash 1214 以及我的鞭子

<div align="center">

# 电子水晶球 · Weather Crystal Ball

**基于 ESP32-S3 的圆形屏桌面摆件：可转动的 3D 雪景球、实时天气与时钟、手机网页配网管理，以及海景灯塔智能助手状态指示**

仓库包含三个可独立编译的子工程：

| 子工程                                             | 说明                            | 文档                                     |
| ----------------------------------------------- | ----------------------------- | -------------------------------------- |
| [`weather-crystal-ball/`](weather-crystal-ball) | 主固件：3D 场景、天气时钟、配网与网页管理        | [详细文档](weather-crystal-ball/README.md) |
| [`board-selftest/`](board-selftest)             | 硬件自检固件：逐项验证屏幕、无线、传感器、喇叭、触摸与电池 | [详细文档](board-selftest/README.md)       |
| [`touchkey-tune/`](touchkey-tune)               | 触摸按键调试工具：实时波形、在线调参、Wi-Fi 干扰测试 | [详细文档](touchkey-tune/README.md)        |

## 目录

- [功能特性](#功能特性)
- [支持的场景](#支持的场景)
- [硬件规格](#硬件规格)
- [快速开始](#快速开始)
- [编译配置](#编译配置)
- [命令行工具](#命令行工具)
- [项目结构](#项目结构)
- [其他子工程](#其他子工程)
- [常见问题](#常见问题)
- [文档](#文档)

## 功能特性

- **3D 雪景球**：ShapoGFX 渲染的立体场景，倾斜设备可从不同角度观察，摇晃会惊起一片飞雪。
- **时间光照**：清晨、白天、黄昏、夜晚四套天空与光照随当地时间平滑渐变。
- **实时天气**：对接 Open-Meteo 公开接口，中文城市名自动地理编码，支持多城市切换，每 300 秒刷新。
- **手机网页配网**：首次上电自建 `SnowGlobe-Setup` 热点与强制门户，连上手机即可配置；局域网内用 `http://snowglobe.local` 管理。
- **文字与定时提醒**：屏幕叠加文字，支持打字机、渐显、涟漪、符文解码等进出动画；可设置每天固定时刻的提醒。
- **海景灯塔 Agent 状态**：把灯塔当作电脑端智能助手的状态指示灯，等待对话、等待确认、任务完成、出错四种状态对应不同的灯室颜色、光束、海面与浪花；等待确认时圆屏边缘显示倒计时圆弧。
- **触摸与省电**：单击切换城市（信息栏隐藏时播放叠加文字），长按弹出信息栏，按住 3 秒重校姿态传感器；低电量自动降亮度，可选空闲休眠。
- **资源管理**：立牌 `.sst` 模型、文字脚本、定时文字存放在 LittleFS 分区，网页或命令行上传后立即生效。

## 支持的场景

| 模型 ID        | 名称   | 说明                   |
| ------------ | ---- | -------------------- |
| `house`      | 雪屋   | 带烟囱的小屋，默认场景          |
| `tree`       | 四季树  | 挂满装饰的松树，随季节变化        |
| `dog`        | 小狗   | 会做动作的小狗，配套网页动作面板     |
| `standee`    | 立牌   | 由任意图片生成的 Q 版立牌       |
| `lighthouse` | 海景灯塔 | 灯塔、程序化海面与光束，联动智能助手状态 |

> 模型在编译时选定，每次固件只打包一个模型及其专属网页；切换模型需重新编译烧写。

## 硬件规格

| 项目    | 参数                                                             |
| ----- | -------------------------------------------------------------- |
| 主控    | ESP32-S3R8，双核 240 MHz                                          |
| 存储    | 8 MB Flash（4 MB app 分区 + 4032 KB LittleFS 分区），8 MB Octal PSRAM |
| 屏幕    | BOE 1.8 英寸 ST77916，360×360，QSPI 接口，无触摸层，已旋转 180°               |
| 姿态传感器 | LSM6DS3TR-C，I2C 地址 0x6A，INT1 接 GPIO16                          |
| 触摸按键  | 铜箔焊盘 U9 经 510 Ω 接 GPIO6（触摸通道 6）                                |
| 电池检测  | VBAT 1:1 分压接 GPIO4（ADC1_CH3）                                   |
| 屏幕电源  | LCD_IOVCC 使能 GPIO8，低电平有效；背光 GPIO7，高电平点亮                        |
| 音频    | MAX98357A I2S 功放（引脚已预留，主固件未启用）                                 |
| 旧调试板  | Kconfig 可切换到 `snowglobe_board`（MPU6050，屏幕电源高有效）                |

引脚定义见 [`weather-crystal-ball/main/boards/snowglobe_prod_board/board_config.h`](weather-crystal-ball/main/boards/snowglobe_prod_board/board_config.h)。

## 快速开始

### 1. 环境准备

需要 ESP-IDF **v6.1.1** 与 Python 3（命令行工具只用标准库）。激活环境：

```sh
# Linux / macOS / WSL，路径按本机安装位置调整
. ~/.espressif/tools/activate_idf_v6.1.1.sh
```

原生 Windows 请在 ESP-IDF 自带的命令行里执行下面同样的 `idf.py` 命令。

### 2. 获取代码

```sh
git clone https://github.com/dggduu/esp32s3-weather-crystal-ball.git
cd esp32s3-weather-crystal-ball/weather-crystal-ball
```

首次编译会自动下载 `managed_components/` 下的组件依赖（button、touch_button、littlefs 等），无需手动安装。

### 3. 选择板子、场景与功能

```sh
idf.py set-target esp32s3
idf.py menuconfig
```

在 `SnowGlobe Application` 菜单里关注三项：

| 配置项                                        | 可选值                                                    |
| ------------------------------------------ | ------------------------------------------------------ |
| `Target board`                             | `snowglobe_prod_board`（量产板，默认）、`snowglobe_board`（旧调试板） |
| `Diorama model compiled into the firmware` | `house`、`tree`、`dog`、`standee`、`lighthouse`            |
| `Feature switches`                         | 天气、时间、文字浮层、定时文字、文件管理、配网                                |

也可以直接用命令行工具修改：

```sh
python3 tools/snowglobe_cli.py config set model lighthouse
python3 tools/snowglobe_cli.py config show
```

### 4. 编译并烧录

```sh
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

| 烧录端口           | 说明                           |
| -------------- | ---------------------------- |
| `/dev/ttyUSB0` | USB 转串口，Windows 下为 `COM5` 之类 |
| `/dev/ttyACM0` | ESP32-S3 原生 USB 接口           |

`flash` 会一次写入引导程序、程序、分区表和 LittleFS 资源镜像；`monitor` 查看 115200 串口日志，按 `Ctrl` 和 `]` 退出。编译产物位于 `build/echomouth-boe18-st77916-snowglobe.bin` 与 `build/littlefs.bin`。

### 5. 手机配网

1. 手机连接设备发出的开放热点 `SnowGlobe-Setup`。
2. 浏览器打开 `http://192.168.7.1`，选择家里的 Wi-Fi 并填写密码。
3. 设备在 15 秒内验证连接，成功后屏幕切入雪景球主画面并记住网络，下次开机自动连接。

> 仅支持 2.4 GHz 网络。配网后管理页面位于 `http://snowglobe.local`。

### 6. 日常操作

| 操作            | 方式                                      |
| ------------- | --------------------------------------- |
| 切换城市 / 播放叠加文字 | 轻触触摸按键                                  |
| 弹出信息栏         | 长按触摸按键（6 秒无操作自动收起）                      |
| 重新校准姿态传感器     | 按住按键 3 秒                                |
| 管理页面          | 浏览器打开 `http://snowglobe.local`          |
| 命令行控制         | `python3 tools/snowglobe_cli.py status` |
| 串口调试          | 串口输入 `help` 查看全部命令                      |

## 编译配置

- 修改 `main/Kconfig.projbuild` 后需重新执行 `idf.py menuconfig` 保存，或运行 `idf.py reconfigure`，新选项才会写入 `sdkconfig`。
- 修改 `sdkconfig.defaults` 后需删除 `sdkconfig` 再编译。
- 换模型、换板子、开关功能都会改变编译内容，必须重新 `idf.py build` 并烧写。
- 旧设备首次升级到本版本时需完整烧写一次（含分区表与资源镜像），之后只更新资源可单独烧写 `build/littlefs.bin`。

## 命令行工具

[`weather-crystal-ball/tools/snowglobe_cli.py`](weather-crystal-ball/tools/snowglobe_cli.py) 用于通过 HTTP 管理设备与本地编译配置，默认访问 `http://snowglobe.local`，可用 `--host` 或环境变量 `SNOWGLOBE_HOST` 覆盖：

```sh
python3 tools/snowglobe_cli.py status                              # 设备状态
python3 tools/snowglobe_cli.py config set model dog                # 修改编译配置
python3 tools/snowglobe_cli.py text set --line "你好" --duration 4000 --play
python3 tools/snowglobe_cli.py timed-text set --enable --entry "08:00=记得喝水"
python3 tools/snowglobe_cli.py agent waiting_confirm --countdown 30
python3 tools/snowglobe_cli.py file ls                             # 查看设备文件
python3 tools/snowglobe_cli.py resource sync                       # 上传 data/ 下的资源
python3 tools/img2standee.py --input 你的图片.png                   # 图片转立牌模型
```

其他辅助脚本：`tools/img2standee_batch.py` 批量生成立牌，`tools/make_fonts.py` 生成点阵字体，`tools/make_dog_model.py` 与 `tools/make_lighthouse_model.py` 重新生成模型头文件，`tools/host_lighthouse/` 在电脑上离线渲染灯塔预览图。

## 项目结构

```text
esp32s3-weather-crystal-ball/
├── weather-crystal-ball/          主固件
│   ├── main/
│   │   ├── app/                   画面合成与交互主循环
│   │   ├── boards/                板级实现：snowglobe_prod_board、snowglobe_board
│   │   ├── models/                场景模型：house、tree、dog、standee、lighthouse
│   │   ├── modes/                 显示模式与内嵌网页：snowglobe、weather、text、
│   │   │                          timed_text、files、dog、agent
│   │   ├── network/               Wi-Fi 配网、强制门户、mDNS、SNTP
│   │   ├── weather/               天气服务，weathers/openmeteo 为数据源
│   │   ├── storage/               LittleFS 资源读写
│   │   ├── board/  imu/  key/  web/  config.hpp 等
│   │   └── CMakeLists.txt / Kconfig.projbuild
│   ├── components/                第三方组件：shapo-gfx、esp_lcd_st77916、touchkey
│   ├── data/                      打包进 LittleFS 的初始资源（模型清单、文字、定时文字）
│   ├── tools/                     命令行工具、资源生成脚本、host_lighthouse 桌面预览
│   ├── partitions.csv             4 MB app + 4032 KB littlefs
│   └── README.md                  主固件详细技术文档
├── board-selftest/                硬件自检固件
├── touchkey-tune/                 触摸按键调试工具
└── README.md
```

## 其他子工程

**硬件自检**（自行焊接样机后建议先跑一遍）：

```sh
cd board-selftest
idf.py set-target esp32s3
idf.py menuconfig        # Board Function Tests 勾选要测的项目
idf.py build flash monitor
```

包含 Wi-Fi 天线、IMU、LCD、I2S 音频、触摸按键、电池 ADC、HTTP 客户端、USB CDC 八项测试，由 Kconfig 独立开关，串口 115200 打印每项 PASS/FAIL 及心跳，判定标准见 [board-selftest/README.md](board-selftest/README.md)。

**触摸调参**（不灵敏或误触时使用）：

```sh
cd touchkey-tune
idf.py -p COM5 flash monitor
```

固件内置 `touch>` 串口终端和 ASCII 波形，配套 `tools/touch_tuner.py` 提供 PC 端实时波形与阈值、长按时间、消抖的在线调整，调好后导出 `BOARD_KEY_*` 宏粘贴回主固件 `board_config.h`。详见 [touchkey-tune/README.md](touchkey-tune/README.md)。

## 常见问题

- **屏幕白屏，只显示两个网址**：设备尚未配网，连接 `SnowGlobe-Setup` 后打开 `http://192.168.7.1` 完成配置。
- **配网提交后提示失败**：检查密码与是否为 2.4 GHz 网络，设备会自动回到配网页面，重新提交即可。
- **添加城市或天气一直不更新**：确认编译时天气功能已开启，路由器可以访问外网（需要网页认证的公共网络不行）。
- **网页切换模型没有反应**：只能切到已编译进固件的模型，需在 `menuconfig` 选中后重新编译烧写。
- **触摸不灵敏或误触**：用 `touchkey-tune/` 观察波形并调整阈值与消抖，再写回 `board_config.h` 重新编译。
- **放置一段时间后黑屏**：开启了空闲休眠，轻触按键即可唤醒。

更多排查细节见 [weather-crystal-ball/README.md](weather-crystal-ball/README.md)。

## 文档

| 文档                                                                                           | 内容                                |
| -------------------------------------------------------------------------------------------- | --------------------------------- |
| [weather-crystal-ball/README.md](weather-crystal-ball/README.md)                             | 主固件功能、接口定义、网页与 HTTP API、资源管理、排查方法 |
| [board-selftest/README.md](board-selftest/README.md)                                         | 自检项判定标准、硬件引脚表                     |
| [touchkey-tune/README.md](touchkey-tune/README.md)                                           | 触摸调参、串口命令、Wi-Fi 干扰测试              |
| [weather-crystal-ball/THIRD\_PARTY\_NOTICES.md](weather-crystal-ball/THIRD_PARTY_NOTICES.md) | 第三方组件授权说明                         |
