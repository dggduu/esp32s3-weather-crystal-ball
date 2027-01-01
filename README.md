# Weather Crystal Ball

基于 ESP32-S3 的圆形屏桌面摆件，提供可交互的 3D 雪景球、天气时钟、手机网页配网与资源管理。

## 项目结构

| 目录 | 说明 |
| --- | --- |
| `weather-crystal-ball/` | 主固件：3D 场景、天气时钟、配网与网页管理 |
| `board-selftest/` | 硬件自检固件：屏幕、无线、传感器、音频、触摸与电池 |
| `touchkey-tune/` | 触摸按键调试工具：实时波形、阈值调参、干扰测试 |

## 功能

- **3D 雪景球**：ShapoGFX 软件渲染，设备倾斜可改变观察角度，摇晃可惊起飞雪。
- **天气时钟**：Open-Meteo 天气数据、中文城市检索、逐小时预报与当地时间显示。
- **网页管理**：Wi-Fi 配网、城市管理、文件上传、资源选择和串口替代控制。
- **文字浮层**：打字机、渐显、涟漪、符文解码等进出动画，可配置定时提醒。
- **触摸交互**：短按切换内容，长按打开信息栏，3 秒长按重新校准 IMU。
- **省电策略**：低电量降低背光，可选空闲休眠。

## 硬件

| 项目 | 参数 |
| --- | --- |
| 主控 | ESP32-S3R8，双核 240 MHz |
| Flash | 8 MB（4 MB app + LittleFS 资源分区） |
| PSRAM | 8 MB Octal |
| 屏幕 | 1.8 英寸 360×360 QSPI 圆形屏 |
| IMU | LSM6DS3TR-C（量产板）/ MPU6050（开发板） |
| 触摸 | GPIO6 铜箔触摸按键 |
| 电池 | VBAT 1:1 分压 ADC 检测 |

## 构建

需要 ESP-IDF v6.1.1 与 Python 3。

```sh
cd weather-crystal-ball
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
idf.py -p [SERIAL_PORT] flash monitor
```

在 `SnowGlobe Application` 中可选板子、场景模型和功能开关。首次编译会自动拉取依赖。

## 配网与管理

1. 设备首次启动会创建 `SnowGlobe-Setup` 热点。
2. 手机连接热点后打开强制门户完成配网。
3. 配网成功后可通过 `http://snowglobe.local` 打开管理页。

## 触摸操作

| 操作 | 动作 |
| --- | --- |
| 短按 | 切换城市 / 播放浮层文字 |
| 长按 | 显示信息栏 |
| 长按 3 秒 | 重新校准 IMU |

## 相关文档

- 硬件自检：`board-selftest/README.md`
- 触摸调参：`touchkey-tune/README.md`
- 第三方授权：`weather-crystal-ball/THIRD_PARTY_NOTICES.md`
