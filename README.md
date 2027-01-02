# Weather Crystal Ball

基于 ESP32-S3 的圆形屏桌面摆件，包含可交互的 3D 雪景球、实时天气时钟、手机网页配网与资源管理，并提供独立的 3D 地球仪模式。

## 版本

| 版本 | 说明 |
| --- | --- |
| `v0.0.1` | 当前全部内容：文档、Earth 3D 地球模式、卫星相机视角、IP 定位与模式化 LittleFS 资源 |

## 项目结构

| 目录 | 说明 |
| --- | --- |
| `weather-crystal-ball/` | 主固件：雪景球、天气时钟、网页管理、Earth 模式 |
| `standee-maker/` | 独立网页应用（JS 库 + 离线 PWA）：在手机/电脑浏览器本地把图片转换为立牌 `.sst` 资源 |
| `board-selftest/` | 硬件自检固件：屏幕、无线、传感器、音频、触摸与电池 |
| `touchkey-tune/` | 触摸按键调试工具：实时波形、阈值调参、干扰测试 |

## 雪景球模式

- **3D 雪景球**：ShapoGFX 软件渲染，设备倾斜可改变观察角度，摇晃可惊起飞雪。
- **天气时钟**：Open-Meteo 天气数据、中文城市检索、逐小时预报与当地时间显示。
- **网页管理**：Wi-Fi 配网、城市管理、文件上传、资源选择和串口替代控制。
- **文字浮层**：打字机、渐显、涟漪、符文解码等进出动画，可配置定时提醒。
- **触摸交互**：短按切换内容，长按打开信息栏，3 秒长按重新校准 IMU。
- **省电策略**：低电量降低背光，可选空闲休眠。

可用场景由编译期模型选择决定：

| 模型 | 说明 |
| --- | --- |
| `house` | 雪屋，默认场景 |
| `tree` | 四季树，随季节变化 |
| `dog` | 动作小狗，配套网页动作面板 |
| `standee` | 由图片生成的 Q 版立牌（用 `standee-maker/` 网页应用转换图片） |

### 立牌图片转换（standee-maker）

`standee-maker/` 是独立于固件的 JS 库 + 可离线 PWA 网页应用，转换全部在手机/电脑浏览器内完成：

- 选择 PNG/JPG/WebP → 抠白底、裁剪缩放、ARGB4444 贴图、轮廓拉伸侧壁 → 生成 `.sst`（256 贴图约 142 KB），
  结果与 `weather-crystal-ball/tools/img2standee.py` 逐字节一致。
- 下载 `.sst` 后在设备网页“模型与文件 → 立牌模型资源”上传；或在 HTTP/localhost 打开页面时直接填写设备地址
  （默认 `http://192.168.7.1`）一键上传并切换立牌。
- 在线版：<https://dggduu.github.io/esp32s3-weather-crystal-ball/>（GitHub Pages 自动部署，
  在仓库 Settings → Pages 里把 Source 设为 GitHub Actions 即可启用；只发布 `standee-maker/` 目录）。
  打开后可“添加到主屏幕”，Service Worker 缓存应用外壳，连接设备热点（无外网）时同样可用；
  也可把该目录复制到任意 HTTPS 静态站点自托管。

详细用法与 JS 库 API 见 `standee-maker/README.md`。

## Earth 模式

固件内置独立编译期显示模式，可在 `Display mode / diorama model` 中选择：

- 真实昼夜/云层贴图，固定的日夜氛围与地球自转。
- 卫星相机视角：IMU 控制相机绕地球轨道，星空随视角投影显示。
- IP 定位：通过公共 IP 服务获取城市与坐标，失败时回退到默认城市。
- SNTP 同步 UTC 时间，昼夜晨昏线随真实时间变化。
- 居中信息浮层：城市、坐标、当地时间、UTC 偏移与自动旋转状态。
- 触摸操作：短按切换自动旋转，长按打开浮层；浮层 6 秒无操作自动关闭。
- 持续按住超过 5 秒视为拿起摆动，自动隐藏 HUD。

详细实现见 `weather-crystal-ball/main/modes/earth/README.md`。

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

## 构建与烧录

需要 ESP-IDF v6.1.1 与 Python 3。

### 主固件

```sh
cd weather-crystal-ball
idf.py set-target esp32s3
idf.py menuconfig
idf.py build
idf.py -p [SERIAL_PORT] flash monitor
```

在 `SnowGlobe Application` 中选择板子、显示模式和功能开关。首次编译会自动拉取依赖。

## 配网与管理

1. 设备首次启动会创建 `SnowGlobe-Setup` 热点。
2. 手机连接热点后打开强制门户完成配网。
3. 配网成功后可通过 `http://snowglobe.local` 打开管理页。

## LittleFS 资源

每个显示模式的资源在源码目录中独立维护，构建时只打包当前模式所需文件：

```text
weather-crystal-ball/data/modes/house/model/house.json
weather-crystal-ball/data/modes/dog/model/dog.json
weather-crystal-ball/data/modes/tree/model/tree.json
weather-crystal-ball/data/modes/standee/model/standee.json
weather-crystal-ball/data/modes/snowglobe/common/text/
weather-crystal-ball/data/modes/snowglobe/common/timed_text/
weather-crystal-ball/data/modes/standee/standee/
weather-crystal-ball/data/modes/earth/earth/
```

## 触摸操作

| 操作 | 动作 |
| --- | --- |
| 短按 | 雪景球切换城市；Earth 模式切换自动旋转 |
| 长按 | 显示信息浮层 |
| 长按 3 秒 | 雪景球重新校准 IMU |
| 长按超过 5 秒 | 视为拿起摆动，自动隐藏浮层 |

## 相关文档

- 立牌转换网页应用 / JS 库：`standee-maker/README.md`
- 主固件 Earth 模式：`weather-crystal-ball/main/modes/earth/README.md`
- 硬件自检：`board-selftest/README.md`
- 触摸调参：`touchkey-tune/README.md`
- 第三方授权：`weather-crystal-ball/THIRD_PARTY_NOTICES.md`、`weather-crystal-ball/main/modes/earth/README.md`
