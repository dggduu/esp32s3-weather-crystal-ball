# Earth 模式（360×360 圆形屏，ESP32-S3）

Earth 是 `weather-crystal-ball` 固件中的一个**独立编译期显示模式**，由 `Display mode / diorama model compiled into the firmware` 这一个 Kconfig choice 选择，而不是运行时切换：

| 选择 | 固件内容 |
|---|---|
| `house` / `dog` / `tree` / `standee` | 雪景球 / Diorama 模式 + 对应模型；天气、文字浮层、定时文字、文件管理、狗气泡等选项才出现 |
| `earth` | 仅 Earth 模式（`main/modes/earth`）+ 时间/配网/SNTP；雪景球专属的天气、文字、文件、模型选项在 menuconfig 中隐藏，固件里也不编译 |

`sdkconfig.defaults` 默认选择 `earth`；要回到雪景球，在 `menuconfig → Display mode / diorama model` 选择 `house` 等并重新编译（或 `python tools/snowglobe_cli.py config set model house`）。

- **天气**保持独立网络服务 / Web 模块；Earth 模式不编译天气页面，只用 `city_store` 的选中城市经纬度和 `weather::cacheGet`（可选）时区；没有天气数据也能工作。
- **HUD 基类**：`main/app/hud_base.hpp` 的 `HudBase` 统一管理 `show/hide/toggle/visible`、触摸活动重置和**无操作自动关闭**（默认 6 s）。雪景球 `Hud` 与 Earth `EarthHud` 都继承它，只实现各自绘制。
- **长按 > 5 s**：认为用户拿起水晶球在摆动，此时强制隐藏 HUD/浮层，并在松手前不再显示（`Frame::keyHeld` 由板级 `key_->pressed()` 提供）。
- **GUI 靠中心**：半球透镜会畸变外圈，Earth 浮层固定在 `x=76..284, y=112..240` 的中心安全区；雪景球 HUD 也保持原有内缩布局。

## 文件

```text
main/app/hud_base.hpp        HUD 基类（可见性、触摸活动、自动关闭）
main/modes/earth/
├── earth_math.hpp           经纬度球面坐标、聚焦视角、近似太阳位置
├── earth_model.*            经纬度球体（默认 32×16，顶点/索引在 PSRAM）
├── earth_texture.*          从 littlefs /earth/*.tex 加载 512×256 RGB565_SWAPPED 到 PSRAM
├── earth_daynight.*         昼/夜/云顶点着色器与材质（昼夜固定开启）
├── earth_atmosphere.*       自定义 span 着色器：外圈光晕 + 地表雾化（RGB565_SWAPPED 写回）
├── earth_renderer.*         Graphics3D 5 层场景；按条带 renderStrip()，双核双上下文
├── earth_overlay.*          EarthOverlay 绘制 + EarthHud（继承 HudBase）
└── earth_scene.*            自动旋转、IMU 局部视角、SNTP 昼夜、星空背景、触摸响应
data/modes/earth/earth/
├── earth_day_512x256.tex
├── earth_night_512x256.tex
└── earth_clouds_512x256.tex
```

每个显示模式的 littlefs 源文件各自独立放在 `data/modes/<mode>/`，CMake 只把当前选中模式的文件打进 littlefs 镜像：
- `data/modes/<house|dog|tree|standee>/model/<id>.json` → `/model/<id>.json`
- `data/modes/snowglobe/common/{text,timed_text}/` → `/text`、`/timed_text`
- `data/modes/standee/standee/` → `/standee`
- `data/modes/earth/earth/` → `/earth`
因此 Earth 镜像只含 `/earth`，狗模式镜像只含 `/model/dog.json` + 雪景球公共浮层文件，互不混入。

贴图为 RGB565_SWAPPED（大端字节序存储，little-endian CPU 读入后即为 ShapoGFX `RGB565_SWAPPED`），由 NASA Blue Marble: Next Generation（NASA Earth Observatory）、NASA Black Marble 2016（NASA Earth Observatory / Suomi NPP VIIRS）与 Solar System Scope 2K clouds（Solar System Scope / INOVE，CC BY 4.0）缩放生成并集成在本仓库。

## 触摸、IMU 与 HUD 超时

| 输入 | 动作 |
|---|---|
| 短按（< 0.8 s） | 切换自动旋转开 / 关（默认开，8°/s 自转） |
| 长按（0.8 s） | 显示 / 隐藏居中信息浮层；无操作 6 s 自动关闭，任意按键/触摸活动会重新计时 |
| 持续按住 > 5 s | 视为拿起水晶球摆动：立即隐藏浮层，松手前不再显示 |
| IMU | `OrbitController` 的 yaw/pitch 作为**卫星相机轨道偏移**（约 ±60°/±30°）；停止转动后保持角度，不自动回弹 |

Earth 模式已去掉长按 3 s 的 IMU 校准 / 视角复位；IMU 零偏由 `OrbitController` 在静止时自动估计。

浮层内容：选中城市、当地时间（大号）、日期与时区、经纬度、自动旋转状态、触摸提示。未同步时间显示 `--:--` 与“时间未同步”。

## IP 定位（为什么之前显示上海）

旧实现直接取 `city_store` 的选中城市（默认是上海），并不是按 IP 定位，所以总显示上海。现在 Earth 模式新增 `earth_geo.*`：

- 后台任务等待 Wi-Fi 连接后依次请求 `http://ip-api.com/json/?fields=status,country,regionName,city,lat,lon,timezone,offset` → `https://ipwho.is/` → `https://ipapi.co/json/`（带证书包，8 s 超时，`net::BusyGuard` 标记网络忙），解析出城市、国家、经纬度、时区和 UTC 偏移。
- 结果通过 `take()` 交给渲染循环，Earth 的标记、城市名、坐标和当地时间改用 IP 定位结果，并自动把视角聚焦到该城市；未拿到结果或全部服务失败时，才回退到 `city_store` 的选中城市（默认上海），并周期性重试（15 s）。
- IP 定位仅用于城市级展示；若你的出口 IP 本身被库解析为上海，仍会显示上海（日志 `earth_geo: IP location ...` 可确认）。
- 日志示例：`earth_geo: IP location Beijing, China (39.90, 116.41) tz Asia/Shanghai offset +480 min`、`earth: location from IP -> Beijing, China ...`。

## SNTP 与昼夜

- 现有网络任务在 Wi-Fi 连接后启动 SNTP；成功后系统 UTC 时间有效（`platform::localTime()` 以年份 ≥ 2024 判断）。
- `EarthScene::update()` 每帧按系统 UTC 计算近似太阳直射点（Cooper 赤纬 + 时差 + 时角，误差约 1–2°），得到地球地理坐标系中的太阳方向；昼夜贴在正确地理位置上并随地球自转保持不动。
- SNTP 同步前保留上次有效方向（首次用春分正午兜底），浮层显示“时间未同步”；同步后下一帧自动切换为真实 UTC 昼夜。
- 昼夜与云层固定开启，不提供开关。云层亮度跟随日照：随晨昏线淡出，夜面基本不可见（ADD 混合无法压暗，任何恒定底亮都会在城市灯光上发灰）。
- **云层漂移**：云球相对地表绕极轴缓慢东移（`earth_scene.cpp` 的 `cloudDrift_`，0.010 rad/s，约 10.5 分钟自转一圈），与 8°/s 的地球自转叠加，形成云层缓慢偏移的效果。

## 视觉：不占满屏、带星星、雾化

- **卫星视角相机**：地球只绕极轴自转（`spinYaw`，8°/s），相机在轨道上绕地球运动（`camYaw/camPitch`，IMU 偏移叠加在其上），始终 `lookAt` 地心。初始视角按 IP 城市经度把地球转到正面、按城市纬度抬高相机，使城市居中；IMU 转动时是相机在动，地球不会整体倾斜。
- 360×360 逻辑屏，默认相机距离 4.75，地球半径约 124 px（直径约 248 px），四周留出约 56 px 给星空与大气光晕，不再“糊满全屏”。
- **星空**：800 颗恒星方向均匀分布在天球上，每帧在 update() 里投影到屏幕坐标并缓存（含正弦表闪烁与按亮度分级的 1/2/3 px 星点），draw() 只做整数条带过滤——旧实现每个条带都重复投影全部星星，约合每帧 36 次冗余浮点矩阵运算。相机随 IMU 环绕时星空随之移动，产生“从卫星上看地球”的视差感。
- 地球本身仍保留 5 层：外圈光晕（span shader，球后）→ 白天不透明 → 夜间加色 → 云层加色 → 地表雾化（span shader，球前），昼侧边缘有蓝雾过渡，夜侧保留城市灯光。
- 选中城市用小金点标记，随自转移动、转到背面隐藏。
- **定点运算**：大气光晕/雾化两个 span shader 的 RGB565 快速路径已全部改为整数定点（Q8 像素坐标 + Q12/Q14 系数、整数 isqrt、smoothstep 查找表），不再逐像素做浮点 sqrt 与浮点→整型转换；宿主对照测试中定点与浮点公式最大通道偏差 ≤ 2.4/255（RGB565 量化级别）。两个 pass 的相机朝向 quad 也收缩到各自的实际作用范围（光晕环 / 圆盘包围盒），span 循环从全屏 ~26 万次/帧降到 ~7 万次/帧。
- **贴图**：512×256 RGB565_SWAPPED，由 `tools/prepare_earth_textures.py` 从 `ref/` 里的 NASA Blue Marble / Black Marble（灰度灯光版）与 Solar System Scope 云层生成（`--size 512`，Pillow + numpy）。

## 性能与内存（针对真机 4 fps 的优化）

真机日志显示旧配置（48×24、5 层、arena 在 PSRAM、512 贴图）约 4.3–4.6 fps（draw ~175 ms/核、update ~45 ms）。当前版本按嵌入式约束收紧：

| 项目 | 旧配置 | 当前配置 |
|---|---|---|
| 球体网格 | 48×24 | **32×16**（detail 0；1=48×24，2=64×32） |
| 可见三角形/帧（5 层合计） | ~2350 | **~1014**（宿主模拟实测） |
| arena | 384 KiB，PSRAM | **160 KiB，内部 SRAM**（`Memory::FAST`；宿主实测 used 129.7 KiB / 160 KiB） |
| 贴图 | 256×128 ×3 = 192 KiB，PSRAM | **512×256 ×3 = 768 KiB，PSRAM**（屏幕面积不变，采样带宽基本不变，细节翻倍） |
| spanCapacity | 320 | **192**（实测峰值 102） |
| 屏幕占比 | 半径 142 px（+光晕接近满屏） | **半径 ~124 px**，星空留白 |
| HUD | 常开 | 继承 `HudBase`，6 s 无操作自动关闭 |

宿主模拟 360×360 RGB565_SWAPPED、10 行分条、双上下文验证（相机偏移视角）：`tris=1086 drop=0/0 layers=5 span=107/192 arena=137804/163840`。内部 SRAM arena 和更小贴图是针对真机 PSRAM 延迟的主要优化；实际帧率仍需上板确认（日志会打印 update/draw/out 耗时）。

## 构建与预编译固件

已验证 ESP-IDF v6.1.1，ESP32-S3：

```sh
idf.py set-target esp32s3
idf.py build
idf.py -p PORT flash monitor
```

当前 Earth 模式构建：littlefs 镜像只包含 `/earth` 三张 512×256 贴图（768 KiB）。`weather-crystal-ball/firmware-earth-mode/` 保存了对应产物（`*.bin` 被根 `.gitignore` 忽略）：

```sh
esptool.py --chip esp32s3 -b 460800 write_flash \
  0x0 firmware-earth-mode/bootloader.bin \
  0x8000 firmware-earth-mode/partition-table.bin \
  0x10000 firmware-earth-mode/echomouth-boe18-st77916-snowglobe.bin \
  0x410000 firmware-earth-mode/littlefs.bin
```

雪景球模式（`house` 等）的 Kconfig 依赖与 HUD 基类改动也保留；切换模式后重新 `idf.py build` 即可。
