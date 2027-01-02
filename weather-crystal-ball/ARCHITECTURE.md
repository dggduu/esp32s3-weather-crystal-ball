# 架构分层

```
main/                 应用层
components/middleware/ 中间件层（可移植接口 + 数据模型）
components/drivers/    驱动层（按功能/芯片实现基类）
components/bsp/        BSP 层（基板 API + 具体子板）
components/shapo-gfx/  第三方图形库
```

## components/middleware
- `include/platform/*.hpp`：驱动基类（`Filesystem`、`DisplayDriver`、`KeyDriver`、`ImuDriver`/`ImuTypes`）。
- `src/platform_registry.cpp`：基类实例注册表（由 boot 注入）。
- `include/network.hpp`、`include/web.hpp`、`city_store/`、`weather/`：应用可见的网络门户契约与天气/城市数据模型。
- `include/json_lite.hpp`、`include/features.hpp`：公共工具与编译开关。

## components/drivers
按功能再按芯片/后端组织，实现 middleware 基类：
- `display/st77916/`：ST77916 面板（`platform::DisplayDriver`）
- `imu/lsm6ds3trc/`、`imu/mpu6050/`：IMU 传感器驱动（`imu::ImuDriver`）
- `key/esp32_touch/`：ESP32-S3 触摸按键（`platform::KeyDriver`）
- `fs/littlefs/`：littlefs 文件系统（`platform::Filesystem`）
- `net/esp32/`：Wi-Fi 配网/mDNS/HTTP 服务端/SNTP（network 具体实现）
- `net/openmeteo/`：Open-Meteo 天气 provider
- 外部托管依赖声明在 `drivers/idf_component.yml`

## components/bsp
- `base_board/`：`board::BaseBoard`（子板实现的抽象基类）、共享运行时 `BspBoard`、通用 IMU 设备、标准按键层、显示条带输出服务。
- `<board>/`：具体子板，只提供 `board_config.h`、实现基类差异并组合驱动实例。

## main（应用层）
- `main.cpp` → `boot/`：组合根（绑定驱动实例、注册板子/天气 provider/模式）。
- `app/`：应用核心；`scene/` 共享雪景球场景；`ui/` 界面辅助；`model/` 模型接口与注册表。
- `services/storage/`：应用层存储 API（基于 `platform::Filesystem`）。
- `features/`：weather/files/text/timed_text 页面与功能 + 生成注册表。
- `modes/`：仅显示模式（house/dog/tree/standee/earth）；各模式 `setup.cpp` 自注册模型/回调。

依赖方向：`main → middleware 接口 + bsp API`，`drivers 实现 middleware 基类`，`bsp 组合 drivers 并实现 BaseBoard`。
